/* Minimal AArch64 instruction emitter for the on-device PPU JIT.
 *
 * Encodings are A64 base instructions (no SIMD). The emitter only produces
 * instructions the PPU JIT needs; branch placeholders are patched within the
 * block builder. */
#ifndef DCP3_A64_EMIT_H
#define DCP3_A64_EMIT_H

#include <cstddef>
#include <cstdint>
#include <vector>

struct A64Builder {
    std::vector<uint32_t> words;

    size_t pos() const { return words.size(); }
    void emit(uint32_t w) { words.push_back(w); }

    /* Move immediate. mov_imm64 always zero-extends the 64-bit value;
     * mov_imm32 zero-extends to 32 bits. */
    void movz(int rd, uint16_t imm, int shift_bits = 0, bool is64 = true);
    void movk(int rd, uint16_t imm, int shift_bits = 0, bool is64 = true);
    void movn(int rd, uint16_t imm, int shift_bits = 0, bool is64 = true);
    void mov_imm64(int rd, uint64_t imm);
    void mov_imm32(int rd, uint32_t imm);
    void mov_reg(int rd, int rn);
    void mov_wreg(int rd, int rn);

    void add_imm(bool is64, int rd, int rn, uint16_t imm12);
    void sub_imm(bool is64, int rd, int rn, uint16_t imm12);
    void add_reg(bool is64, int rd, int rn, int rm);
    void adds_reg(bool is64, int rd, int rn, int rm);
    void adcs_reg(bool is64, int rd, int rn, int rm);
    void sub_reg(bool is64, int rd, int rn, int rm);
    void subs_reg(bool is64, int rd, int rn, int rm);
    void sbcs_reg(bool is64, int rd, int rn, int rm);
    void and_reg(bool is64, int rd, int rn, int rm);
    void and_imm32(int rd, int rn, uint32_t imm);
    void bic_reg(bool is64, int rd, int rn, int rm);
    void orr_reg(bool is64, int rd, int rn, int rm);
    void eor_reg(bool is64, int rd, int rn, int rm);
    void lslv(bool is64, int rd, int rn, int rm);
    void lsrv(bool is64, int rd, int rn, int rm);
    void asrv(bool is64, int rd, int rn, int rm);
    void lsl_imm(bool is64, int rd, int rn, unsigned shift);
    void lsr_imm(bool is64, int rd, int rn, unsigned shift);
    void ror_imm(bool is64, int rd, int rn, unsigned shift);
    void cset(bool is64, int rd, int cond);
    void mul(bool is64, int rd, int rn, int rm);
    void sxtb(int rd, int rn);
    void sxth(int rd, int rn);
    void sxtw(int rd, int rn);

    /* Unsigned-offset load/store from a base register. Offsets are byte
     * offsets and must be naturally aligned. */
    void ldr_uoff(bool is64, int rt, int rn, uint32_t off);
    void str_uoff(bool is64, int rt, int rn, uint32_t off);
    void ldrb_uoff(int rt, int rn, uint32_t off);
    void ldrh_uoff(int rt, int rn, uint32_t off);
    void ldrb_reg(int rt, int rn, int rm);
    void strb_uoff(int rt, int rn, uint32_t off);
    void strh_uoff(int rt, int rn, uint32_t off);
    void rev_w(int rd, int rn);
    void rev16_w(int rd, int rn);
    void rev_x(int rd, int rn);
    void fmov_s_w(int fd, int wn);
    void fmov_w_s(int wn, int fs);
    void fcvt_d_s(int dd, int fs);
    void fcvt_s_d(int ds, int dd);
    void ldr_d_uoff(int dt, int rn, uint32_t off);
    void str_d_uoff(int dt, int rn, uint32_t off);
    void fadd_d(int rd, int rn, int rm);
    void fsub_d(int rd, int rn, int rm);
    void fmul_d(int rd, int rn, int rm);
    void fdiv_d(int rd, int rn, int rm);
    void fsqrt_d(int rd, int rn);
    void fmadd_d(int rd, int rn, int rm, int ra);
    void fmsub_d(int rd, int rn, int rm, int ra);
    void fnmadd_d(int rd, int rn, int rm, int ra);
    void fnmsub_d(int rd, int rn, int rm, int ra);
    void fadd_s(int rd, int rn, int rm);
    void fsub_s(int rd, int rn, int rm);
    void fmul_s(int rd, int rn, int rm);
    void fdiv_s(int rd, int rn, int rm);
    void fsqrt_s(int rd, int rn);
    void fmadd_s(int rd, int rn, int rm, int ra);
    void fmsub_s(int rd, int rn, int rm, int ra);
    void fnmadd_s(int rd, int rn, int rm, int ra);
    void fnmsub_s(int rd, int rn, int rm, int ra);
    void fcmp_d(int rn, int rm);
    void fcvtzs_w_d(int wd, int dn);
    void fcvtzs_x_d(int xd, int dn);
    void scvtf_d_x(int dd, int xn);
    void clz_w(int rd, int rn);
    void clz_x(int rd, int rn);
    void smull(int rd, int rn, int rm);
    void umull(int rd, int rn, int rm);
    void ldar_x(int rt, int rn);

    size_t cbz_placeholder(bool is64, int rt, bool nz = false);
    void patch_cbz(size_t at, size_t target);
    size_t tbz_placeholder(int rt, unsigned bit, bool nz = false);
    void patch_tbz(size_t at, size_t target);
    size_t b_placeholder();
    void patch_b(size_t at, size_t target);

    void blr_reg(int rn);
    void br_reg(int rn);
    void ret();
    void dmb_ish();
    void isb();

    /* Advanced SIMD (NEON) helpers. Vector registers are 0..31, esize is
     * 0=8-bit, 1=16-bit, 2=32-bit lanes. */
    void ldr_q(int qt, int rn, uint32_t off);
    void str_q(int qt, int rn, uint32_t off);
    void neon_dup(int vd, int wn, int esize);
    void neon_movi(int vd, unsigned imm8, int cmode, bool invert);
    void neon_add(int vd, int vn, int vm, int esize);
    void neon_sub(int vd, int vn, int vm, int esize);
    void neon_cmeq(int vd, int vn, int vm, int esize);
    void neon_cmgt(int vd, int vn, int vm, int esize);
    void neon_cmhi(int vd, int vn, int vm, int esize);
    void neon_fmla(int vd, int vn, int vm);
    void neon_fadd(int vd, int vn, int vm);
    void neon_fsub(int vd, int vn, int vm);
    void neon_and(int vd, int vn, int vm);
    void neon_orr(int vd, int vn, int vm);
    void neon_eor(int vd, int vn, int vm);
    void neon_bic(int vd, int vn, int vm);
    void neon_orn(int vd, int vn, int vm);
    void neon_mvn(int vd, int vn);
    void neon_ushl(int vd, int vn, int vm, int esize);
    void neon_sshl(int vd, int vn, int vm, int esize);
    void neon_ushr(int vd, int vn, unsigned shift);
    void neon_sshr(int vd, int vn, unsigned shift);
    void neon_bsl(int vd, int vn, int vm);
    void neon_clz(int vd, int vn);
    void neon_tbl1(int vd, int vn, int vm);
    void neon_tbl2(int vd, int vn, int vt);
    void neon_rev32(int vd, int vn);
};

#endif
