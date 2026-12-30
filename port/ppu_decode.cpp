#include "ppu_decode.h"

#include <cstring>

namespace {

inline uint32_t bits(uint32_t x, int start, int end)
{
    int shift = 31 - end;
    uint32_t mask = (1u << (end - start + 1)) - 1u;
    return (x >> shift) & mask;
}
inline uint32_t bit(uint32_t x, int pos) { return (x >> (31 - pos)) & 1u; }

inline int32_t sext16(uint32_t v) { return (int32_t)(int16_t)(v & 0xffffu); }
inline int32_t sext26(uint32_t v)
{
    v &= 0x03ffffffu;
    return (int32_t)((v & 0x02000000u) ? (v | 0xfc000000u) : v);
}

int spr_number(uint32_t raw)
{
    uint32_t raw_spr = (raw >> 11) & 0x3ffu;
    return (int)(((raw_spr & 0x1f) << 5) | ((raw_spr >> 5) & 0x1f));
}

void base_fields(uint32_t raw, PpuInsn* o)
{
    o->raw = raw;
    o->rd = (uint8_t)bits(raw, 6, 10);
    o->ra = (uint8_t)bits(raw, 11, 15);
    o->rb = (uint8_t)bits(raw, 16, 20);
    o->frc = (uint8_t)bits(raw, 21, 25);
    o->rc_bit = bit(raw, 31) != 0;
    o->simm = sext16(raw & 0xffffu);
    o->imm = raw & 0xffffu;
}

void set_dform(PpuInsn* o, PpuOp op)
{
    o->op = op;
    o->simm = sext16(o->raw & 0xffffu);
    o->imm = o->raw & 0xffffu;
}

} // namespace

bool ppu_decode(uint32_t raw, uint32_t addr, PpuInsn* out)
{
    if (!out) return false;
    PpuInsn o;
    o.raw = raw;
    o.addr = addr;
    o.op = PPU_OP_UNKNOWN;
    base_fields(raw, &o);

    uint32_t opcd = bits(raw, 0, 5);
    switch (opcd) {
    case 2: /* tdi - recognized but not executed */ break;
    case 3: /* twi */ break;
    case 4: o.op = PPU_OP_VMX; break;
    case 7: set_dform(&o, PPU_OP_MULLI); break;
    case 8: set_dform(&o, PPU_OP_SUBFIC); break;
    case 10:
        o.op = PPU_OP_CMPLI;
        o.bf = (uint8_t)bits(raw, 6, 8);
        o.l_bit = (uint8_t)bit(raw, 10);
        o.ra = (uint8_t)bits(raw, 11, 15);
        o.simm = sext16(raw & 0xffffu);
        break;
    case 11:
        o.op = PPU_OP_CMPI;
        o.bf = (uint8_t)bits(raw, 6, 8);
        o.l_bit = (uint8_t)bit(raw, 10);
        o.ra = (uint8_t)bits(raw, 11, 15);
        o.simm = sext16(raw & 0xffffu);
        break;
    case 12: set_dform(&o, PPU_OP_ADDIC); break;
    case 13: set_dform(&o, PPU_OP_ADDIC_DOT); break;
    case 14: set_dform(&o, PPU_OP_ADDI); break;
    case 15: set_dform(&o, PPU_OP_ADDIS); break;
    case 16:
        o.op = PPU_OP_BC;
        o.bo = (uint8_t)bits(raw, 6, 10);
        o.bi = (uint8_t)bits(raw, 11, 15);
        o.aa = bit(raw, 30) != 0;
        o.lk = bit(raw, 31) != 0;
        {
            int32_t bd = (int32_t)(bits(raw, 16, 29) << 2);
            if (bd & 0x8000) bd |= ~0xffff;
            o.simm = bd;
            o.target = (uint32_t)((o.aa ? 0u : addr) + (uint32_t)bd);
        }
        break;
    case 17:
        if (bit(raw, 30)) {
            o.op = PPU_OP_SC;
            o.target = addr + 4;
        }
        break;
    case 18:
        o.op = PPU_OP_B;
        o.lk = bit(raw, 31) != 0;
        o.aa = bit(raw, 30) != 0;
        {
            int32_t li = sext26(bits(raw, 6, 29) << 2);
            o.simm = li;
            o.target = (uint32_t)((o.aa ? 0u : addr) + (uint32_t)li);
        }
        break;
    case 19:
        {
            uint32_t xo = bits(raw, 21, 30);
            o.bo = (uint8_t)bits(raw, 6, 10);
            o.bi = (uint8_t)bits(raw, 11, 15);
            o.lk = bit(raw, 31) != 0;
            if (xo == 16) {
                o.op = PPU_OP_BCLR;
                o.aa = false;
            } else if (xo == 528) {
                o.op = PPU_OP_BCCTR;
                o.aa = false;
            } else if (xo == 50) {
                break; /* rfi */
            } else if (xo == 150) {
                o.op = PPU_OP_ISYNC;
            } else {
                o.cr_bt = (uint8_t)bits(raw, 6, 10);
                o.cr_ba = (uint8_t)bits(raw, 11, 15);
                o.cr_bb = (uint8_t)bits(raw, 16, 20);
                switch (xo) {
                case 0: o.op = PPU_OP_MCRF; break;
                case 257: o.op = PPU_OP_CRAND; break;
                case 449: o.op = PPU_OP_CROR; break;
                case 193: o.op = PPU_OP_CRXOR; break;
                case 33: o.op = PPU_OP_CRNOR; break;
                case 225: o.op = PPU_OP_CRNAND; break;
                case 289: o.op = PPU_OP_CREQV; break;
                case 129: o.op = PPU_OP_CRANDC; break;
                case 417: o.op = PPU_OP_CRORC; break;
                default: break;
                }
            }
        }
        break;
    case 20:
        o.op = PPU_OP_RLWIMI;
        o.sh = (uint8_t)bits(raw, 16, 20);
        o.mb = (uint8_t)bits(raw, 21, 25);
        o.me = (uint8_t)bits(raw, 26, 30);
        break;
    case 21:
        o.op = PPU_OP_RLWINM;
        o.sh = (uint8_t)bits(raw, 16, 20);
        o.mb = (uint8_t)bits(raw, 21, 25);
        o.me = (uint8_t)bits(raw, 26, 30);
        break;
    case 23:
        o.op = PPU_OP_RLWNM;
        o.rb = (uint8_t)bits(raw, 16, 20);
        o.mb = (uint8_t)bits(raw, 21, 25);
        o.me = (uint8_t)bits(raw, 26, 30);
        break;
    case 24: set_dform(&o, PPU_OP_ORI); break;
    case 25: set_dform(&o, PPU_OP_ORIS); break;
    case 26: set_dform(&o, PPU_OP_XORI); break;
    case 27: set_dform(&o, PPU_OP_XORIS); break;
    case 28: set_dform(&o, PPU_OP_ANDI_DOT); break;
    case 29: set_dform(&o, PPU_OP_ANDIS_DOT); break;
    case 30:
        {
            uint32_t sub4 = bits(raw, 27, 30);
            uint32_t sub3 = bits(raw, 27, 29);
            uint32_t sh = bits(raw, 16, 20) | (bit(raw, 30) << 5);
            uint32_t mb = bits(raw, 21, 25) | (bit(raw, 26) << 5);
            uint32_t rb = bits(raw, 16, 20);
            switch (sub3) {
            case 0: o.op = PPU_OP_RLDICL; o.sh = (uint8_t)sh; o.mb = (uint8_t)mb; break;
            case 1: o.op = PPU_OP_RLDICR; o.sh = (uint8_t)sh; o.mb = (uint8_t)mb; break;
            case 2: o.op = PPU_OP_RLDIC; o.sh = (uint8_t)sh; o.mb = (uint8_t)mb; break;
            case 3: o.op = PPU_OP_RLDIMI; o.sh = (uint8_t)sh; o.mb = (uint8_t)mb; break;
            default:
                if (sub4 == 8) {
                    o.op = PPU_OP_RLDCL;
                    o.rb = (uint8_t)rb;
                    o.mb = (uint8_t)mb;
                } else if (sub4 == 9) {
                    o.op = PPU_OP_RLDCR;
                    o.rb = (uint8_t)rb;
                    o.mb = (uint8_t)mb;
                }
                break;
            }
        }
        break;
    case 31:
        {
            uint32_t xo10 = bits(raw, 21, 30);
            uint32_t xo9 = bits(raw, 22, 30);
            o.oe = bit(raw, 21) != 0;
            switch (xo9) {
            case 202: o.op = PPU_OP_ADDZE; break;
            case 234: o.op = PPU_OP_ADDME; break;
            case 200: o.op = PPU_OP_SUBFZE; break;
            case 232: o.op = PPU_OP_SUBFME; break;
            case 104: o.op = PPU_OP_NEG; break;
            case 266: o.op = PPU_OP_ADD; break;
            case 10: o.op = PPU_OP_ADDC; break;
            case 138: o.op = PPU_OP_ADDE; break;
            case 40: o.op = PPU_OP_SUBF; break;
            case 8: o.op = PPU_OP_SUBFC; break;
            case 136: o.op = PPU_OP_SUBFE; break;
            case 235: o.op = PPU_OP_MULLW; break;
            case 75: o.op = PPU_OP_MULHW; break;
            case 11: o.op = PPU_OP_MULHWU; break;
            case 491: o.op = PPU_OP_DIVW; break;
            case 459: o.op = PPU_OP_DIVWU; break;
            case 233: o.op = PPU_OP_MULLD; break;
            case 73: o.op = PPU_OP_MULHD; break;
            case 9: o.op = PPU_OP_MULHDU; break;
            case 489: o.op = PPU_OP_DIVD; break;
            case 457: o.op = PPU_OP_DIVDU; break;
            default: break;
            }
            if (o.op != PPU_OP_UNKNOWN) break;
            switch (xo10) {
            case 28: o.op = PPU_OP_AND; break;
            case 444: o.op = PPU_OP_OR; break;
            case 316: o.op = PPU_OP_XOR; break;
            case 476: o.op = PPU_OP_NAND; break;
            case 124: o.op = PPU_OP_NOR; break;
            case 284: o.op = PPU_OP_EQV; break;
            case 60: o.op = PPU_OP_ANDC; break;
            case 412: o.op = PPU_OP_ORC; break;
            case 954: o.op = PPU_OP_EXTSB; break;
            case 922: o.op = PPU_OP_EXTSH; break;
            case 986: o.op = PPU_OP_EXTSW; break;
            case 26: o.op = PPU_OP_CNTLZW; break;
            case 58: o.op = PPU_OP_CNTLZD; break;
            case 24: o.op = PPU_OP_SLW; break;
            case 536: o.op = PPU_OP_SRW; break;
            case 792: o.op = PPU_OP_SRAW; break;
            case 824: o.op = PPU_OP_SRAWI; o.sh = o.rb; break;
            case 27: o.op = PPU_OP_SLD; break;
            case 539: o.op = PPU_OP_SRD; break;
            case 794: o.op = PPU_OP_SRAD; break;
            case 826: o.op = PPU_OP_SRADI; o.sh = o.rb; break;
            case 827: o.op = PPU_OP_SRADI; o.sh = (uint8_t)(o.rb + 32); break;
            case 0:
                o.op = PPU_OP_CMP;
                o.bf = (uint8_t)bits(raw, 6, 8);
                o.l_bit = (uint8_t)bit(raw, 10);
                break;
            case 32:
                o.op = PPU_OP_CMPL;
                o.bf = (uint8_t)bits(raw, 6, 8);
                o.l_bit = (uint8_t)bit(raw, 10);
                break;
            case 339:
                o.op = PPU_OP_MFSPR;
                o.spr = (uint32_t)spr_number(raw);
                break;
            case 467:
                o.op = PPU_OP_MTSPR;
                o.spr = (uint32_t)spr_number(raw);
                break;
            case 19: o.op = PPU_OP_MFCR; break;
            case 144: o.op = PPU_OP_MTCRF; o.crm = (uint8_t)bits(raw, 12, 19); break;
            case 598: o.op = PPU_OP_SYNC; break;
            case 278: o.op = PPU_OP_DCBT; break;
            case 246: o.op = PPU_OP_DCBTST; break;
            case 758: o.op = PPU_OP_DCBA; break;
            case 86:  o.op = PPU_OP_DCBF; break;
            case 54:  o.op = PPU_OP_DCBST; break;
            case 982: o.op = PPU_OP_ICBI; break;
            case 1014: o.op = PPU_OP_DCBZ; break;
            /* VMX / AltiVec memory forms live in opcode 31 too. */
            case 6:   o.op = PPU_OP_VMX; break;   /* lvsl */
            case 7:   o.op = PPU_OP_VMX; break;   /* lvebx */
            case 38:  o.op = PPU_OP_VMX; break;   /* lvsr */
            case 39:  o.op = PPU_OP_VMX; break;   /* lvehx */
            case 71:  o.op = PPU_OP_VMX; break;   /* lvewx */
            case 103: o.op = PPU_OP_VMX; break;   /* lvx */
            case 135: o.op = PPU_OP_VMX; break;   /* stvebx */
            case 167: o.op = PPU_OP_VMX; break;   /* stvehx */
            case 199: o.op = PPU_OP_VMX; break;   /* stvewx */
            case 231: o.op = PPU_OP_VMX; break;   /* stvx */
            case 359: o.op = PPU_OP_VMX; break;   /* lvxl */
            case 487: o.op = PPU_OP_VMX; break;   /* stvxl */
            case 519: o.op = PPU_OP_VMX; break;   /* lvlx */
            case 551: o.op = PPU_OP_VMX; break;   /* lvrx */
            case 647: o.op = PPU_OP_VMX; break;   /* stvlx */
            case 679: o.op = PPU_OP_VMX; break;   /* stvrx */
            case 775: o.op = PPU_OP_VMX; break;   /* lvlxl */
            case 807: o.op = PPU_OP_VMX; break;   /* lvrxl */
            case 903: o.op = PPU_OP_VMX; break;   /* stvlxl */
            case 935: o.op = PPU_OP_VMX; break;   /* stvrxl */
            case 23: o.op = PPU_OP_LWZX; break;
            case 55: o.op = PPU_OP_LWZUX; break;
            case 87: o.op = PPU_OP_LBZX; break;
            case 119: o.op = PPU_OP_LBZUX; break;
            case 151: o.op = PPU_OP_STWX; break;
            case 183: o.op = PPU_OP_STWUX; break;
            case 215: o.op = PPU_OP_STBX; break;
            case 247: o.op = PPU_OP_STBUX; break;
            case 279: o.op = PPU_OP_LHZX; break;
            case 311: o.op = PPU_OP_LHZUX; break;
            case 343: o.op = PPU_OP_LHAX; break;
            case 375: o.op = PPU_OP_LHAUX; break;
            case 407: o.op = PPU_OP_STHX; break;
            case 439: o.op = PPU_OP_STHUX; break;
            case 21: o.op = PPU_OP_LDX; break;
            case 53: o.op = PPU_OP_LDUX; break;
            case 149: o.op = PPU_OP_STDX; break;
            case 181: o.op = PPU_OP_STDUX; break;
            case 341: o.op = PPU_OP_LWAX; break;
            case 373: o.op = PPU_OP_LWAUX; break;
            case 20: o.op = PPU_OP_LWARX; break;
            case 84: o.op = PPU_OP_LDARX; break;
            case 150: o.op = PPU_OP_STWCX; break;
            case 214: o.op = PPU_OP_STDCX; break;
            case 535: o.op = PPU_OP_LFSX; break;
            case 567: o.op = PPU_OP_LFSUX; break;
            case 599: o.op = PPU_OP_LFDX; break;
            case 631: o.op = PPU_OP_LFDUX; break;
            case 663: o.op = PPU_OP_STFSX; break;
            case 695: o.op = PPU_OP_STFSUX; break;
            case 727: o.op = PPU_OP_STFDX; break;
            case 759: o.op = PPU_OP_STFDUX; break;
            case 983: o.op = PPU_OP_STFIWX; break;
            case 534: o.op = PPU_OP_LWBRX; break;
            case 662: o.op = PPU_OP_STWBRX; break;
            case 790: o.op = PPU_OP_LHBRX; break;
            case 918: o.op = PPU_OP_STHBRX; break;
            case 532: o.op = PPU_OP_LDBRX; break;
            case 660: o.op = PPU_OP_STDBRX; break;
            default: break;
            }
        }
        break;
    case 32: set_dform(&o, PPU_OP_LWZ); break;
    case 33: set_dform(&o, PPU_OP_LWZU); break;
    case 34: set_dform(&o, PPU_OP_LBZ); break;
    case 35: set_dform(&o, PPU_OP_LBZU); break;
    case 36: set_dform(&o, PPU_OP_STW); break;
    case 37: set_dform(&o, PPU_OP_STWU); break;
    case 38: set_dform(&o, PPU_OP_STB); break;
    case 39: set_dform(&o, PPU_OP_STBU); break;
    case 40: set_dform(&o, PPU_OP_LHZ); break;
    case 41: set_dform(&o, PPU_OP_LHZU); break;
    case 42: set_dform(&o, PPU_OP_LHA); break;
    case 43: set_dform(&o, PPU_OP_LHAU); break;
    case 44: set_dform(&o, PPU_OP_STH); break;
    case 45: set_dform(&o, PPU_OP_STHU); break;
    case 48: set_dform(&o, PPU_OP_LFS); break;
    case 49: set_dform(&o, PPU_OP_LFSU); break;
    case 50: set_dform(&o, PPU_OP_LFD); break;
    case 51: set_dform(&o, PPU_OP_LFDU); break;
    case 52: set_dform(&o, PPU_OP_STFS); break;
    case 53: set_dform(&o, PPU_OP_STFSU); break;
    case 54: set_dform(&o, PPU_OP_STFD); break;
    case 55: set_dform(&o, PPU_OP_STFDU); break;
    case 58:
        o.simm = (int32_t)(int16_t)(raw & 0xfffcu);
        o.imm = raw & 0xfffcu;
        switch (bits(raw, 30, 31)) {
        case 0: o.op = PPU_OP_LD; break;
        case 1: o.op = PPU_OP_LDU; break;
        case 2: o.op = PPU_OP_LWA; break;
        default: break;
        }
        break;
    case 62:
        o.simm = (int32_t)(int16_t)(raw & 0xfffcu);
        o.imm = raw & 0xfffcu;
        switch (bits(raw, 30, 31)) {
        case 0: o.op = PPU_OP_STD; break;
        case 1: o.op = PPU_OP_STDU; break;
        default: break;
        }
        break;
    case 59:
        {
            uint32_t xo5 = bits(raw, 26, 30);
            switch (xo5) {
            case 21: o.op = PPU_OP_FADD_S; break;
            case 20: o.op = PPU_OP_FSUB_S; break;
            case 25: o.op = PPU_OP_FMUL_S; break;
            case 18: o.op = PPU_OP_FDIV_S; break;
            case 29: o.op = PPU_OP_FMADD_S; break;
            case 28: o.op = PPU_OP_FMSUB_S; break;
            case 31: o.op = PPU_OP_FNMADD_S; break;
            case 30: o.op = PPU_OP_FNMSUB_S; break;
            case 22: o.op = PPU_OP_FSQRT_S; break;
            default: break;
            }
        }
        break;
    case 63:
        {
            uint32_t xo5 = bits(raw, 26, 30);
            uint32_t xo10 = bits(raw, 21, 30);
            switch (xo5) {
            case 21: o.op = PPU_OP_FADD; break;
            case 20: o.op = PPU_OP_FSUB; break;
            case 25: o.op = PPU_OP_FMUL; break;
            case 18: o.op = PPU_OP_FDIV; break;
            case 29: o.op = PPU_OP_FMADD; break;
            case 28: o.op = PPU_OP_FMSUB; break;
            case 31: o.op = PPU_OP_FNMADD; break;
            case 30: o.op = PPU_OP_FNMSUB; break;
            case 23: o.op = PPU_OP_FSEL; break;
            case 22: o.op = PPU_OP_FSQRT; break;
            default: break;
            }
            if (o.op == PPU_OP_UNKNOWN) {
                switch (xo10) {
                case 0: o.op = PPU_OP_FCMPU; break;
                case 32: o.op = PPU_OP_FCMPO; break;
                case 12: o.op = PPU_OP_FRSP; break;
                case 14: o.op = PPU_OP_FCTIW; break;
                case 15: o.op = PPU_OP_FCTIWZ; break;
                case 814: o.op = PPU_OP_FCTID; break;
                case 815: o.op = PPU_OP_FCTIDZ; break;
                case 846: o.op = PPU_OP_FCFID; break;
                case 40: o.op = PPU_OP_FNEG; break;
                case 72: o.op = PPU_OP_FMR; break;
                case 264: o.op = PPU_OP_FABS; break;
                case 136: o.op = PPU_OP_FNABS; break;
                default: break;
                }
            }
            if (o.op == PPU_OP_FCMPU || o.op == PPU_OP_FCMPO) {
                o.bf = (uint8_t)bits(raw, 6, 8);
                o.rd = (uint8_t)bits(raw, 11, 15);
                o.ra = (uint8_t)bits(raw, 11, 15);
                o.rb = (uint8_t)bits(raw, 16, 20);
                o.frc = 0;
            }
        }
        break;
    default:
        break;
    }
    *out = o;
    return o.op != PPU_OP_UNKNOWN;
}

const char* ppu_op_name(PpuOp op)
{
    switch (op) {
    case PPU_OP_B: return "b";
    case PPU_OP_BC: return "bc";
    case PPU_OP_BCLR: return "bclr";
    case PPU_OP_BCCTR: return "bcctr";
    case PPU_OP_SC: return "sc";
    case PPU_OP_CRAND: return "crand";
    case PPU_OP_CROR: return "cror";
    case PPU_OP_CRXOR: return "crxor";
    case PPU_OP_CRNOR: return "crnor";
    case PPU_OP_CRNAND: return "crnand";
    case PPU_OP_CREQV: return "creqv";
    case PPU_OP_CRANDC: return "crandc";
    case PPU_OP_CRORC: return "crorc";
    case PPU_OP_MCRF: return "mcrf";
    case PPU_OP_SYNC: return "sync";
    case PPU_OP_ISYNC: return "isync";
    case PPU_OP_DCBT: return "dcbt";
    case PPU_OP_DCBTST: return "dcbtst";
    case PPU_OP_DCBA: return "dcba";
    case PPU_OP_DCBF: return "dcbf";
    case PPU_OP_DCBST: return "dcbst";
    case PPU_OP_ICBI: return "icbi";
    case PPU_OP_DCBZ: return "dcbz";
    case PPU_OP_ADDI: return "addi";
    case PPU_OP_ADDIS: return "addis";
    case PPU_OP_ADDIC: return "addic";
    case PPU_OP_ADDIC_DOT: return "addic.";
    case PPU_OP_SUBFIC: return "subfic";
    case PPU_OP_MULLI: return "mulli";
    case PPU_OP_ORI: return "ori";
    case PPU_OP_ORIS: return "oris";
    case PPU_OP_XORI: return "xori";
    case PPU_OP_XORIS: return "xoris";
    case PPU_OP_ANDI_DOT: return "andi.";
    case PPU_OP_ANDIS_DOT: return "andis.";
    case PPU_OP_CMP: return "cmp";
    case PPU_OP_CMPL: return "cmpl";
    case PPU_OP_CMPI: return "cmpi";
    case PPU_OP_CMPLI: return "cmpli";
    case PPU_OP_ADD: return "add";
    case PPU_OP_ADDC: return "addc";
    case PPU_OP_ADDE: return "adde";
    case PPU_OP_ADDME: return "addme";
    case PPU_OP_ADDZE: return "addze";
    case PPU_OP_SUBF: return "subf";
    case PPU_OP_SUBFC: return "subfc";
    case PPU_OP_SUBFE: return "subfe";
    case PPU_OP_SUBFME: return "subfme";
    case PPU_OP_SUBFZE: return "subfze";
    case PPU_OP_NEG: return "neg";
    case PPU_OP_MULLW: return "mullw";
    case PPU_OP_MULLD: return "mulld";
    case PPU_OP_MULHW: return "mulhw";
    case PPU_OP_MULHWU: return "mulhwu";
    case PPU_OP_MULHD: return "mulhd";
    case PPU_OP_MULHDU: return "mulhdu";
    case PPU_OP_DIVW: return "divw";
    case PPU_OP_DIVWU: return "divwu";
    case PPU_OP_DIVD: return "divd";
    case PPU_OP_DIVDU: return "divdu";
    case PPU_OP_AND: return "and";
    case PPU_OP_OR: return "or";
    case PPU_OP_XOR: return "xor";
    case PPU_OP_NAND: return "nand";
    case PPU_OP_NOR: return "nor";
    case PPU_OP_EQV: return "eqv";
    case PPU_OP_ANDC: return "andc";
    case PPU_OP_ORC: return "orc";
    case PPU_OP_EXTSB: return "extsb";
    case PPU_OP_EXTSH: return "extsh";
    case PPU_OP_EXTSW: return "extsw";
    case PPU_OP_CNTLZW: return "cntlzw";
    case PPU_OP_CNTLZD: return "cntlzd";
    case PPU_OP_SLW: return "slw";
    case PPU_OP_SRW: return "srw";
    case PPU_OP_SRAW: return "sraw";
    case PPU_OP_SRAWI: return "srawi";
    case PPU_OP_SLD: return "sld";
    case PPU_OP_SRD: return "srd";
    case PPU_OP_SRAD: return "srad";
    case PPU_OP_SRADI: return "sradi";
    case PPU_OP_RLWINM: return "rlwinm";
    case PPU_OP_RLWIMI: return "rlwimi";
    case PPU_OP_RLWNM: return "rlwnm";
    case PPU_OP_RLDICL: return "rldicl";
    case PPU_OP_RLDICR: return "rldicr";
    case PPU_OP_RLDIC: return "rldic";
    case PPU_OP_RLDIMI: return "rldimi";
    case PPU_OP_RLDCL: return "rldcl";
    case PPU_OP_RLDCR: return "rldcr";
    case PPU_OP_LBZ: return "lbz";
    case PPU_OP_LBZU: return "lbzu";
    case PPU_OP_LBZX: return "lbzx";
    case PPU_OP_LBZUX: return "lbzux";
    case PPU_OP_LHZ: return "lhz";
    case PPU_OP_LHZU: return "lhzu";
    case PPU_OP_LHZX: return "lhzx";
    case PPU_OP_LHZUX: return "lhzux";
    case PPU_OP_LHA: return "lha";
    case PPU_OP_LHAU: return "lhau";
    case PPU_OP_LHAX: return "lhax";
    case PPU_OP_LHAUX: return "lhaux";
    case PPU_OP_LWZ: return "lwz";
    case PPU_OP_LWZU: return "lwzu";
    case PPU_OP_LWZX: return "lwzx";
    case PPU_OP_LWZUX: return "lwzux";
    case PPU_OP_LWA: return "lwa";
    case PPU_OP_LWAX: return "lwax";
    case PPU_OP_LWAUX: return "lwaux";
    case PPU_OP_LD: return "ld";
    case PPU_OP_LDU: return "ldu";
    case PPU_OP_LDX: return "ldx";
    case PPU_OP_LDUX: return "ldux";
    case PPU_OP_LWBRX: return "lwbrx";
    case PPU_OP_LHBRX: return "lhbrx";
    case PPU_OP_LDBRX: return "ldbrx";
    case PPU_OP_STB: return "stb";
    case PPU_OP_STBU: return "stbu";
    case PPU_OP_STBX: return "stbx";
    case PPU_OP_STBUX: return "stbux";
    case PPU_OP_STH: return "sth";
    case PPU_OP_STHU: return "sthu";
    case PPU_OP_STHX: return "sthx";
    case PPU_OP_STHUX: return "sthux";
    case PPU_OP_STW: return "stw";
    case PPU_OP_STWU: return "stwu";
    case PPU_OP_STWX: return "stwx";
    case PPU_OP_STWUX: return "stwux";
    case PPU_OP_STD: return "std";
    case PPU_OP_STDU: return "stdu";
    case PPU_OP_STDX: return "stdx";
    case PPU_OP_STDUX: return "stdux";
    case PPU_OP_STWBRX: return "stwbrx";
    case PPU_OP_STHBRX: return "sthbrx";
    case PPU_OP_STDBRX: return "stdbrx";
    case PPU_OP_LWARX: return "lwarx";
    case PPU_OP_LDARX: return "ldarx";
    case PPU_OP_STWCX: return "stwcx.";
    case PPU_OP_STDCX: return "stdcx.";
    case PPU_OP_LFS: return "lfs";
    case PPU_OP_LFSU: return "lfsu";
    case PPU_OP_LFSX: return "lfsx";
    case PPU_OP_LFSUX: return "lfsux";
    case PPU_OP_LFD: return "lfd";
    case PPU_OP_LFDU: return "lfdu";
    case PPU_OP_LFDX: return "lfdx";
    case PPU_OP_LFDUX: return "lfdux";
    case PPU_OP_STFS: return "stfs";
    case PPU_OP_STFSU: return "stfsu";
    case PPU_OP_STFSX: return "stfsx";
    case PPU_OP_STFSUX: return "stfsux";
    case PPU_OP_STFD: return "stfd";
    case PPU_OP_STFDU: return "stfdu";
    case PPU_OP_STFDX: return "stfdx";
    case PPU_OP_STFDUX: return "stfdux";
    case PPU_OP_STFIWX: return "stfiwx";
    case PPU_OP_MFSPR: return "mfspr";
    case PPU_OP_MTSPR: return "mtspr";
    case PPU_OP_MFCR: return "mfcr";
    case PPU_OP_MTCRF: return "mtcrf";
    case PPU_OP_FADD: return "fadd";
    case PPU_OP_FSUB: return "fsub";
    case PPU_OP_FMUL: return "fmul";
    case PPU_OP_FDIV: return "fdiv";
    case PPU_OP_FMADD: return "fmadd";
    case PPU_OP_FMSUB: return "fmsub";
    case PPU_OP_FNMADD: return "fnmadd";
    case PPU_OP_FNMSUB: return "fnmsub";
    case PPU_OP_FADD_S: return "fadds";
    case PPU_OP_FSUB_S: return "fsubs";
    case PPU_OP_FMUL_S: return "fmuls";
    case PPU_OP_FDIV_S: return "fdivs";
    case PPU_OP_FMADD_S: return "fmadds";
    case PPU_OP_FMSUB_S: return "fmsubs";
    case PPU_OP_FNMADD_S: return "fnmadds";
    case PPU_OP_FNMSUB_S: return "fnmsubs";
    case PPU_OP_FSQRT: return "fsqrt";
    case PPU_OP_FSQRT_S: return "fsqrts";
    case PPU_OP_FRSP: return "frsp";
    case PPU_OP_FMR: return "fmr";
    case PPU_OP_FNEG: return "fneg";
    case PPU_OP_FABS: return "fabs";
    case PPU_OP_FNABS: return "fnabs";
    case PPU_OP_FCTIW: return "fctiw";
    case PPU_OP_FCTIWZ: return "fctiwz";
    case PPU_OP_FCTID: return "fctid";
    case PPU_OP_FCTIDZ: return "fctidz";
    case PPU_OP_FCFID: return "fcfid";
    case PPU_OP_FCMPU: return "fcmpu";
    case PPU_OP_FCMPO: return "fcmpo";
    case PPU_OP_FSEL: return "fsel";
    case PPU_OP_VMX: return "vmx";
    default: return "unknown";
    }
}
