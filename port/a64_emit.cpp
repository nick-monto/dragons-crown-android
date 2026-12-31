#include "a64_emit.h"

#include <cassert>

namespace {
uint32_t reg_field(int r) { return (uint32_t)(r & 31) << 5; }
uint32_t rm_field(int r) { return (uint32_t)(r & 31) << 16; }
uint32_t rd_field(int r) { return (uint32_t)(r & 31); }
}

void A64Builder::movz(int rd, uint16_t imm, int shift_bits, bool is64)
{
    const uint32_t hw = (uint32_t)((shift_bits / 16) & 3);
    emit((is64 ? 0xD2800000u : 0x52800000u) | (hw << 21) |
         ((uint32_t)imm << 5) | rd_field(rd));
}

void A64Builder::movk(int rd, uint16_t imm, int shift_bits, bool is64)
{
    const uint32_t hw = (uint32_t)((shift_bits / 16) & 3);
    emit((is64 ? 0xF2800000u : 0x72800000u) | (hw << 21) |
         ((uint32_t)imm << 5) | rd_field(rd));
}

void A64Builder::movn(int rd, uint16_t imm, int shift_bits, bool is64)
{
    const uint32_t hw = (uint32_t)((shift_bits / 16) & 3);
    emit((is64 ? 0x92800000u : 0x12800000u) | (hw << 21) |
         ((uint32_t)imm << 5) | rd_field(rd));
}

void A64Builder::mov_imm64(int rd, uint64_t imm)
{
    movz(rd, (uint16_t)(imm & 0xffffu), 0, true);
    if (imm >> 16) {
        if ((imm >> 16) & 0xffffu) movk(rd, (uint16_t)(imm >> 16), 16, true);
        if ((imm >> 32) & 0xffffu) movk(rd, (uint16_t)(imm >> 32), 32, true);
        if ((imm >> 48) & 0xffffu) movk(rd, (uint16_t)(imm >> 48), 48, true);
    }
}

void A64Builder::mov_imm32(int rd, uint32_t imm)
{
    movz(rd, (uint16_t)(imm & 0xffffu), 0, false);
    if (imm >> 16) movk(rd, (uint16_t)(imm >> 16), 16, false);
}

void A64Builder::mov_reg(int rd, int rn)
{
    /* mov Xd, Xn == ORR Xd, XZR, Xn */
    orr_reg(true, rd, 31, rn);
}

void A64Builder::mov_wreg(int rd, int rn)
{
    orr_reg(false, rd, 31, rn);
}

void A64Builder::add_imm(bool is64, int rd, int rn, uint16_t imm12)
{
    emit((is64 ? 0x91000000u : 0x11000000u) | ((uint32_t)imm12 << 10) |
         reg_field(rn) | rd_field(rd));
}

void A64Builder::sub_imm(bool is64, int rd, int rn, uint16_t imm12)
{
    emit((is64 ? 0xD1000000u : 0x51000000u) | ((uint32_t)imm12 << 10) |
         reg_field(rn) | rd_field(rd));
}

void A64Builder::add_reg(bool is64, int rd, int rn, int rm)
{
    emit((is64 ? 0x8B000000u : 0x0B000000u) | rm_field(rm) |
         reg_field(rn) | rd_field(rd));
}

void A64Builder::adds_reg(bool is64, int rd, int rn, int rm)
{
    emit((is64 ? 0xAB000000u : 0x2B000000u) | rm_field(rm) |
         reg_field(rn) | rd_field(rd));
}

void A64Builder::adcs_reg(bool is64, int rd, int rn, int rm)
{
    emit((is64 ? 0xBA000000u : 0x3A000000u) | rm_field(rm) |
         reg_field(rn) | rd_field(rd));
}

void A64Builder::sub_reg(bool is64, int rd, int rn, int rm)
{
    emit((is64 ? 0xCB000000u : 0x4B000000u) | rm_field(rm) |
         reg_field(rn) | rd_field(rd));
}

void A64Builder::subs_reg(bool is64, int rd, int rn, int rm)
{
    emit((is64 ? 0xEB000000u : 0x6B000000u) | rm_field(rm) |
         reg_field(rn) | rd_field(rd));
}

void A64Builder::sbcs_reg(bool is64, int rd, int rn, int rm)
{
    emit((is64 ? 0xFA000000u : 0x7A000000u) | rm_field(rm) |
         reg_field(rn) | rd_field(rd));
}

void A64Builder::and_imm32(int rd, int rn, uint32_t imm)
{
    unsigned start = 0, runs = 0, ones = 0;
    for (unsigned i = 0; i < 32; i++) {
        const bool cur = (imm >> i) & 1u;
        const bool prev = (imm >> ((i + 31) & 31)) & 1u;
        if (cur) ones++;
        if (cur && !prev) { start = i; runs++; }
    }
    assert(ones > 0 && ones < 32 && runs == 1);
    const unsigned immr = (32u - start) & 31u;
    const unsigned imms = ones - 1u;
    emit(0x12000000u | (immr << 16) | (imms << 10) |
         reg_field(rn) | rd_field(rd));
}

void A64Builder::and_reg(bool is64, int rd, int rn, int rm)
{
    emit((is64 ? 0x8A000000u : 0x0A000000u) | rm_field(rm) |
         reg_field(rn) | rd_field(rd));
}

void A64Builder::bic_reg(bool is64, int rd, int rn, int rm)
{
    emit((is64 ? 0x8A200000u : 0x0A200000u) | rm_field(rm) |
         reg_field(rn) | rd_field(rd));
}

void A64Builder::orr_reg(bool is64, int rd, int rn, int rm)
{
    emit((is64 ? 0xAA000000u : 0x2A000000u) | rm_field(rm) |
         reg_field(rn) | rd_field(rd));
}

void A64Builder::eor_reg(bool is64, int rd, int rn, int rm)
{
    emit((is64 ? 0xCA000000u : 0x4A000000u) | rm_field(rm) |
         reg_field(rn) | rd_field(rd));
}

void A64Builder::lslv(bool is64, int rd, int rn, int rm)
{
    emit((is64 ? 0x9AC02000u : 0x1AC02000u) | rm_field(rm) |
         reg_field(rn) | rd_field(rd));
}

void A64Builder::lsrv(bool is64, int rd, int rn, int rm)
{
    emit((is64 ? 0x9AC02400u : 0x1AC02400u) | rm_field(rm) |
         reg_field(rn) | rd_field(rd));
}

void A64Builder::asrv(bool is64, int rd, int rn, int rm)
{
    emit((is64 ? 0x9AC02800u : 0x1AC02800u) | rm_field(rm) |
         reg_field(rn) | rd_field(rd));
}

void A64Builder::lsl_imm(bool is64, int rd, int rn, unsigned shift)
{
    if (is64) shift &= 63u; else shift &= 31u;
    if (!shift) { if (is64) mov_reg(rd, rn); else mov_wreg(rd, rn); return; }
    const uint32_t width = is64 ? 64u : 32u;
    const uint32_t immr = (width - shift) & (width - 1u);
    const uint32_t imms = (width - 1u) - shift;
    emit((is64 ? 0xD3400000u : 0x53000000u) | (immr << 16) |
         (imms << 10) | reg_field(rn) | rd_field(rd));
}

void A64Builder::lsr_imm(bool is64, int rd, int rn, unsigned shift)
{
    if (is64) shift &= 63u; else shift &= 31u;
    if (!shift) { if (is64) mov_reg(rd, rn); else mov_wreg(rd, rn); return; }
    const uint32_t width = is64 ? 64u : 32u;
    const uint32_t imms = width - 1u;
    emit((is64 ? 0xD3400000u : 0x53000000u) | (shift << 16) |
         (imms << 10) | reg_field(rn) | rd_field(rd));
}

void A64Builder::ror_imm(bool is64, int rd, int rn, unsigned shift)
{
    if (is64) shift &= 63u; else shift &= 31u;
    if (!shift) { if (is64) mov_reg(rd, rn); else mov_wreg(rd, rn); return; }
    emit((is64 ? 0x93C00000u : 0x13800000u) | reg_field(rn) << 11 |
         (shift << 10) | reg_field(rn) | rd_field(rd));
}

void A64Builder::cset(bool is64, int rd, int cond)
{
    emit((is64 ? 0x9A800400u : 0x1A800400u) | (31u << 16) |
         (((uint32_t)cond ^ 1u) << 12) | (31u << 5) | rd_field(rd));
}

void A64Builder::mul(bool is64, int rd, int rn, int rm)
{
    /* MADD Xd, Xn, Xm, XZR */
    emit((is64 ? 0x9B007C00u : 0x1B007C00u) | rm_field(rm) |
         reg_field(rn) | rd_field(rd));
}

void A64Builder::sxtb(int rd, int rn)
{
    emit(0x93401C00u | reg_field(rn) | rd_field(rd));
}

void A64Builder::sxth(int rd, int rn)
{
    emit(0x93403C00u | reg_field(rn) | rd_field(rd));
}

void A64Builder::sxtw(int rd, int rn)
{
    emit(0x93407C00u | reg_field(rn) | rd_field(rd));
}

void A64Builder::ldr_uoff(bool is64, int rt, int rn, uint32_t off)
{
    const uint32_t scale = is64 ? 8u : 4u;
    assert((off % scale) == 0 && (off / scale) <= 0xfffu);
    const uint32_t imm12 = off / scale;
    emit((is64 ? 0xF9400000u : 0xB9400000u) | (imm12 << 10) |
         reg_field(rn) | rd_field(rt));
}

void A64Builder::str_uoff(bool is64, int rt, int rn, uint32_t off)
{
    const uint32_t scale = is64 ? 8u : 4u;
    assert((off % scale) == 0 && (off / scale) <= 0xfffu);
    const uint32_t imm12 = off / scale;
    emit((is64 ? 0xF9000000u : 0xB9000000u) | (imm12 << 10) |
         reg_field(rn) | rd_field(rt));
}

void A64Builder::ldrb_uoff(int rt, int rn, uint32_t off)
{
    assert(off <= 0xfffu);
    emit(0x39400000u | (off << 10) | reg_field(rn) | rd_field(rt));
}

void A64Builder::ldrh_uoff(int rt, int rn, uint32_t off)
{
    assert((off & 1u) == 0 && (off >> 1) <= 0xfffu);
    emit(0x79400000u | ((off >> 1) << 10) | reg_field(rn) | rd_field(rt));
}

void A64Builder::ldrb_reg(int rt, int rn, int rm)
{
    emit(0x38606800u | rm_field(rm) | reg_field(rn) | rd_field(rt));
}

void A64Builder::strb_uoff(int rt, int rn, uint32_t off)
{
    assert(off <= 0xfffu);
    emit(0x39000000u | (off << 10) | reg_field(rn) | rd_field(rt));
}

void A64Builder::strh_uoff(int rt, int rn, uint32_t off)
{
    assert((off & 1u) == 0 && (off >> 1) <= 0xfffu);
    emit(0x79000000u | ((off >> 1) << 10) | reg_field(rn) | rd_field(rt));
}

void A64Builder::rev_w(int rd, int rn)
{
    emit(0x5AC00800u | reg_field(rn) | rd_field(rd));
}

void A64Builder::rev16_w(int rd, int rn)
{
    emit(0x5AC00400u | reg_field(rn) | rd_field(rd));
}

void A64Builder::rev_x(int rd, int rn)
{
    emit(0xDAC00C00u | reg_field(rn) | rd_field(rd));
}

void A64Builder::fmov_s_w(int fd, int wn)
{
    assert(fd >= 0 && fd < 32 && wn >= 0 && wn < 32);
    emit(0x1E270000u | reg_field(wn) | ((uint32_t)fd & 31u));
}

void A64Builder::fmov_w_s(int wn, int fs)
{
    assert(wn >= 0 && wn < 32 && fs >= 0 && fs < 32);
    emit(0x1E260000u | ((uint32_t)fs << 5) | ((uint32_t)wn & 31u));
}

void A64Builder::fcvt_d_s(int dd, int fs)
{
    assert(dd >= 0 && dd < 32 && fs >= 0 && fs < 32);
    emit(0x1E22C000u | ((uint32_t)fs << 5) | ((uint32_t)dd & 31u));
}

void A64Builder::fcvt_s_d(int ds, int dd)
{
    assert(ds >= 0 && ds < 32 && dd >= 0 && dd < 32);
    emit(0x1E624000u | ((uint32_t)dd << 5) | ((uint32_t)ds & 31u));
}

void A64Builder::ldr_d_uoff(int dt, int rn, uint32_t off)
{
    assert((off & 7u) == 0 && (off >> 3) <= 0xfffu);
    emit(0xFD400000u | ((off >> 3) << 10) | reg_field(rn) | ((uint32_t)dt & 31u));
}

void A64Builder::str_d_uoff(int dt, int rn, uint32_t off)
{
    assert((off & 7u) == 0 && (off >> 3) <= 0xfffu);
    emit(0xFD000000u | ((off >> 3) << 10) | reg_field(rn) | ((uint32_t)dt & 31u));
}

void A64Builder::fadd_d(int rd, int rn, int rm)
{
    emit(0x1E602800u | rm_field(rm) | reg_field(rn) | rd_field(rd));
}
void A64Builder::fsub_d(int rd, int rn, int rm)
{
    emit(0x1E603800u | rm_field(rm) | reg_field(rn) | rd_field(rd));
}
void A64Builder::fmul_d(int rd, int rn, int rm)
{
    emit(0x1E600800u | rm_field(rm) | reg_field(rn) | rd_field(rd));
}
void A64Builder::fdiv_d(int rd, int rn, int rm)
{
    emit(0x1E601800u | rm_field(rm) | reg_field(rn) | rd_field(rd));
}
void A64Builder::fsqrt_d(int rd, int rn)
{
    emit(0x1E61C000u | reg_field(rn) | rd_field(rd));
}
void A64Builder::fmadd_d(int rd, int rn, int rm, int ra)
{
    emit(0x1F400000u | rm_field(rm) | reg_field(rn) | (((uint32_t)ra & 31u) << 10) | rd_field(rd));
}
void A64Builder::fmsub_d(int rd, int rn, int rm, int ra)
{
    emit(0x1F408000u | rm_field(rm) | reg_field(rn) | (((uint32_t)ra & 31u) << 10) | rd_field(rd));
}
void A64Builder::fnmadd_d(int rd, int rn, int rm, int ra)
{
    emit(0x1F600000u | rm_field(rm) | reg_field(rn) | (((uint32_t)ra & 31u) << 10) | rd_field(rd));
}
void A64Builder::fnmsub_d(int rd, int rn, int rm, int ra)
{
    emit(0x1F608000u | rm_field(rm) | reg_field(rn) | (((uint32_t)ra & 31u) << 10) | rd_field(rd));
}
void A64Builder::fadd_s(int rd, int rn, int rm)
{
    emit(0x1E202800u | rm_field(rm) | reg_field(rn) | rd_field(rd));
}
void A64Builder::fsub_s(int rd, int rn, int rm)
{
    emit(0x1E203800u | rm_field(rm) | reg_field(rn) | rd_field(rd));
}
void A64Builder::fmul_s(int rd, int rn, int rm)
{
    emit(0x1E200800u | rm_field(rm) | reg_field(rn) | rd_field(rd));
}
void A64Builder::fdiv_s(int rd, int rn, int rm)
{
    emit(0x1E201800u | rm_field(rm) | reg_field(rn) | rd_field(rd));
}
void A64Builder::fsqrt_s(int rd, int rn)
{
    emit(0x1E21C000u | reg_field(rn) | rd_field(rd));
}
void A64Builder::fmadd_s(int rd, int rn, int rm, int ra)
{
    emit(0x1F000000u | rm_field(rm) | reg_field(rn) | (((uint32_t)ra & 31u) << 10) | rd_field(rd));
}
void A64Builder::fmsub_s(int rd, int rn, int rm, int ra)
{
    emit(0x1F008000u | rm_field(rm) | reg_field(rn) | (((uint32_t)ra & 31u) << 10) | rd_field(rd));
}
void A64Builder::fnmadd_s(int rd, int rn, int rm, int ra)
{
    emit(0x1F200000u | rm_field(rm) | reg_field(rn) | (((uint32_t)ra & 31u) << 10) | rd_field(rd));
}
void A64Builder::fnmsub_s(int rd, int rn, int rm, int ra)
{
    emit(0x1F208000u | rm_field(rm) | reg_field(rn) | (((uint32_t)ra & 31u) << 10) | rd_field(rd));
}

void A64Builder::fcmp_d(int rn, int rm)
{
    emit(0x1E602000u | rm_field(rm) | reg_field(rn));
}

void A64Builder::fcvtzs_w_d(int wd, int dn)
{
    emit(0x1E780000u | reg_field(dn) | rd_field(wd));
}

void A64Builder::fcvtzs_x_d(int xd, int dn)
{
    emit(0x9E780000u | reg_field(dn) | rd_field(xd));
}

void A64Builder::clz_w(int rd, int rn)
{
    emit(0x5AC01000u | reg_field(rn) | rd_field(rd));
}

void A64Builder::clz_x(int rd, int rn)
{
    emit(0xDAC01000u | reg_field(rn) | rd_field(rd));
}

void A64Builder::scvtf_d_x(int dd, int xn)
{
    emit(0x9E620000u | reg_field(xn) | rd_field(dd));
}

void A64Builder::smull(int rd, int rn, int rm)
{
    emit(0x9B207C00u | rm_field(rm) | reg_field(rn) | rd_field(rd));
}

void A64Builder::umull(int rd, int rn, int rm)
{
    emit(0x9BA07C00u | rm_field(rm) | reg_field(rn) | rd_field(rd));
}

void A64Builder::ldar_x(int rt, int rn)
{
    emit(0xC8DFFC00u | reg_field(rn) | rd_field(rt));
}

size_t A64Builder::cbz_placeholder(bool is64, int rt, bool nz)
{
    const uint32_t base = (is64 ? (nz ? 0xB5000000u : 0xB4000000u)
                               : (nz ? 0x35000000u : 0x34000000u));
    const size_t at = words.size();
    emit(base | rd_field(rt));
    return at;
}

void A64Builder::patch_cbz(size_t at, size_t target)
{
    assert(at < words.size() && target <= words.size());
    const int64_t delta = (int64_t)target - (int64_t)at;
    assert(delta >= -(1 << 18) && delta <= (1 << 18));
    const uint32_t imm19 = (uint32_t)(delta & 0x7FFFF);
    words[at] |= (imm19 << 5);
}

size_t A64Builder::tbz_placeholder(int rt, unsigned bit, bool nz)
{
    const uint32_t base = nz ? 0x37000000u : 0x36000000u;
    const uint32_t b5 = (bit & 32u) ? 0x80000000u : 0u;
    const size_t at = words.size();
    emit(base | b5 | ((bit & 31u) << 19) | rd_field(rt));
    return at;
}

void A64Builder::patch_tbz(size_t at, size_t target)
{
    assert(at < words.size() && target <= words.size());
    const int64_t delta = (int64_t)target - (int64_t)at;
    assert(delta >= -(1 << 13) && delta < (1 << 13));
    words[at] |= (uint32_t)(delta & 0x3FFF) << 5;
}

size_t A64Builder::b_placeholder()
{
    const size_t at = words.size();
    emit(0x14000000u);
    return at;
}

void A64Builder::patch_b(size_t at, size_t target)
{
    assert(at < words.size() && target <= words.size());
    const int64_t delta = (int64_t)target - (int64_t)at;
    assert(delta >= -(1 << 25) && delta <= (1 << 25));
    words[at] |= (uint32_t)(delta & 0x03FFFFFF);
}

void A64Builder::blr_reg(int rn)
{
    emit(0xD63F0000u | reg_field(rn));
}

void A64Builder::br_reg(int rn)
{
    emit(0xD61F0000u | reg_field(rn));
}

void A64Builder::ret()
{
    emit(0xD65F03C0u);
}

void A64Builder::dmb_ish()
{
    emit(0xD5033BBFu);
}

/* ---- Advanced SIMD (NEON) ---- */
namespace {
uint32_t neon3(int vd, int vn, int vm, int u, int size, int opcode)
{
    return 0x4E200400u | ((uint32_t)u << 29) | ((uint32_t)size << 22) |
           ((uint32_t)vm << 16) | ((uint32_t)opcode << 11) |
           ((uint32_t)vn << 5) | (uint32_t)vd;
}
int neon_esize(int esize) { return 1 << esize; } /* imm5: B=1, H=2, S=4 */
}

void A64Builder::ldr_q(int qt, int rn, uint32_t off)
{
    assert((off & 15u) == 0 && (off >> 4) <= 0xFFFu);
    emit(0x3DC00000u | ((off >> 4) << 10) | reg_field(rn) | rd_field(qt));
}

void A64Builder::str_q(int qt, int rn, uint32_t off)
{
    assert((off & 15u) == 0 && (off >> 4) <= 0xFFFu);
    emit(0x3D800000u | ((off >> 4) << 10) | reg_field(rn) | rd_field(qt));
}

void A64Builder::neon_dup(int vd, int wn, int esize)
{
    assert(esize >= 0 && esize <= 2);
    emit(0x4E000C00u | ((uint32_t)neon_esize(esize) << 16) |
         reg_field(wn) | rd_field(vd));
}

void A64Builder::neon_movi(int vd, unsigned imm8, int cmode, bool invert)
{
    assert(imm8 <= 0xFFu && cmode >= 0 && cmode <= 0xF);
    emit(0x4F000400u | (invert ? 0x20000000u : 0u) |
         ((imm8 >> 5) << 16) | ((uint32_t)cmode << 12) |
         ((imm8 & 0x1Fu) << 5) | rd_field(vd));
}

void A64Builder::neon_add(int vd, int vn, int vm, int esize)
{ assert(esize >= 0 && esize <= 2); emit(neon3(vd, vn, vm, 0, esize, 16)); }

void A64Builder::neon_sub(int vd, int vn, int vm, int esize)
{ assert(esize >= 0 && esize <= 2); emit(neon3(vd, vn, vm, 1, esize, 16)); }

void A64Builder::neon_cmeq(int vd, int vn, int vm, int esize)
{ assert(esize >= 0 && esize <= 2); emit(neon3(vd, vn, vm, 1, esize, 17)); }

void A64Builder::neon_cmgt(int vd, int vn, int vm, int esize)
{ assert(esize >= 0 && esize <= 2); emit(neon3(vd, vn, vm, 0, esize, 6)); }

void A64Builder::neon_cmhi(int vd, int vn, int vm, int esize)
{ assert(esize >= 0 && esize <= 2); emit(neon3(vd, vn, vm, 1, esize, 6)); }

void A64Builder::neon_fmla(int vd, int vn, int vm)
{ emit(0x4E20CC00u | ((uint32_t)vm << 16) | ((uint32_t)vn << 5) | (uint32_t)vd); }
void A64Builder::neon_fadd(int vd, int vn, int vm)
{ emit(0x4E20D400u | ((uint32_t)vm << 16) | ((uint32_t)vn << 5) | (uint32_t)vd); }
void A64Builder::neon_fsub(int vd, int vn, int vm)
{ emit(0x4EA0D400u | ((uint32_t)vm << 16) | ((uint32_t)vn << 5) | (uint32_t)vd); }

void A64Builder::neon_and(int vd, int vn, int vm) { emit(neon3(vd, vn, vm, 0, 0, 3)); }
void A64Builder::neon_orr(int vd, int vn, int vm) { emit(neon3(vd, vn, vm, 0, 2, 3)); }
void A64Builder::neon_eor(int vd, int vn, int vm) { emit(neon3(vd, vn, vm, 1, 0, 3)); }
void A64Builder::neon_bic(int vd, int vn, int vm) { emit(neon3(vd, vn, vm, 0, 1, 3)); }
void A64Builder::neon_orn(int vd, int vn, int vm) { emit(neon3(vd, vn, vm, 0, 3, 3)); }

void A64Builder::neon_mvn(int vd, int vn)
{
    emit(0x6E205800u | reg_field(vn) | rd_field(vd));
}

void A64Builder::neon_ushl(int vd, int vn, int vm, int esize)
{ assert(esize >= 0 && esize <= 2); emit(neon3(vd, vn, vm, 1, esize, 8)); }

void A64Builder::neon_sshl(int vd, int vn, int vm, int esize)
{ assert(esize >= 0 && esize <= 2); emit(neon3(vd, vn, vm, 0, esize, 8)); }

void A64Builder::neon_ushr(int vd, int vn, unsigned shift)
{
    assert(shift >= 1 && shift <= 8);
    emit(0x6F000400u | ((16u - shift) << 16) | reg_field(vn) | rd_field(vd));
}

void A64Builder::neon_sshr(int vd, int vn, unsigned shift)
{
    assert(shift >= 1 && shift <= 8);
    emit(0x4F000400u | ((16u - shift) << 16) | reg_field(vn) | rd_field(vd));
}

void A64Builder::neon_bsl(int vd, int vn, int vm)
{
    emit(0x6E601C00u | ((uint32_t)vm << 16) | reg_field(vn) | rd_field(vd));
}

void A64Builder::neon_clz(int vd, int vn)
{ emit(0x6EA04800u | ((uint32_t)vn << 5) | (uint32_t)vd); }

void A64Builder::neon_tbl1(int vd, int vn, int vm)
{
    emit(0x4E000000u | ((uint32_t)vm << 16) | ((uint32_t)vn << 5) | (uint32_t)vd);
}

void A64Builder::neon_tbl2(int vd, int vn, int vt)
{
    emit(0x4E002000u | ((uint32_t)vt << 16) | ((uint32_t)vn << 5) | (uint32_t)vd);
    /* second table is vn + 1 */
}

void A64Builder::neon_rev32(int vd, int vn)
{
    emit(0x6E200800u | reg_field(vn) | rd_field(vd));
}

void A64Builder::isb()
{
    emit(0xD5033FDFu);
}
