#include "spu_jit.h"

#include "a64_emit.h"
#include "jit_code_mem.h"

#include "spu_context.h"
#include "spu_helpers.h"
#include "spu_interp.h"

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>

#ifdef __cplusplus
extern "C" {
#endif
void spu_wrch(spu_context* ctx, uint32_t channel, u128 value);
u128 spu_rdch(spu_context* ctx, uint32_t channel);
uint32_t spu_rchcnt(spu_context* ctx, uint32_t channel);
#ifdef __cplusplus
}
#endif

#ifndef _Static_assert
#  define _Static_assert(cond, msg) static_assert(cond, msg)
#endif
#include "spu_interp_tables.inc"

namespace {

/* ---- JIT ABI ----------------------------------------------------------- */
struct SpuV2 {
    uint64_t lo, hi;
};
static_assert(sizeof(SpuV2) == 16 && alignof(SpuV2) == 8, "SpuV2 ABI");

using JitOpFn = SpuV2 (*)(spu_context*, uint32_t, uint32_t, uint32_t, uint32_t);

static inline SpuV2 V(u128 v)
{
    SpuV2 r;
    r.lo = v._u64[0];
    r.hi = v._u64[1];
    return r;
}

/* ---- helper wrappers ---------------------------------------------------
 * Each wrapper has the same five-argument ABI used by the generated code:
 *   SpuV2 f(spu_context* ctx, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
 * The compiler fills only the arguments a wrapper reads; result is returned
 * in x0/x1 and stored into the SPU destination register by the block. */

#define JIT_BIN_LIST(X) \
    X(a, a) X(sf, sf) X(ah, ah) X(sfh, sfh) X(cg, cg) \
    X(and, and) X(or, or) X(xor, xor) X(nand, nand) X(nor, nor) \
    X(andc, andc) X(orc, orc) X(eqv, eqv) \
    X(ceq, ceq) X(ceqh, ceqh) X(ceqb, ceqb) \
    X(cgt, cgt) X(cgth, cgth) X(cgtb, cgtb) \
    X(clgt, clgt) X(clgth, clgth) X(clgtb, clgtb) \
    X(shl, shl) X(shlh, shlh) X(rot, rot) X(rotm, rotm) \
    X(rotma, rotma) X(roth, roth) X(shlqbi, shlqbi) X(shlqby, shlqby) \
    X(rotqbi, rotqbi) X(rotqby, rotqby) X(rotqmby, rotqmby) \
    X(cbx, cbx) X(chx, chx) X(cwx, cwx) X(cdx, cdx) \
    X(mpy, mpy) X(mpyu, mpyu) X(mpyh, mpyh) \
    X(fa, fa) X(fs, fs) X(fm, fm) X(fcgt, fcgt) X(fceq, fceq) \
    X(fi, fi) X(fcmgt, fcmgt) X(fcmeq, fcmeq) \
    X(bg, bg) X(absdb, absdb) X(avgb, avgb) X(sumb, sumb) \
    X(mpys, mpys) X(mpyhh, mpyhh) X(mpyhhu, mpyhhu) \
    X(rothm, rothm) X(rotmah, rothma) X(rotqmbi, rotqmbi) \
    X(rotqbybi, rotqbybi) X(rotqmbybi, rotqmbybi) X(shlqbybi, shlqbybi) \
    X(dfa, dfa) X(dfs, dfs) X(dfm, dfm)

#define DEF_BIN(name, helper) \
    static SpuV2 jit_bin_##name(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d) { \
        (void)k; (void)d; return V(spu_##helper(c->gpr[a], c->gpr[b])); }
JIT_BIN_LIST(DEF_BIN)
#undef DEF_BIN

#define JIT_UN_LIST(X) \
    X(fsm, fsm) X(fsmb, fsmb) X(fsmh, fsmh) \
    X(gb, gb) X(gbb, gbb) X(gbh, gbh) X(clz, clz) X(cntb, cntb) \
    X(xsbh, xsbh) X(xshw, xshw) X(xswd, xswd) X(orx, orx) \
    X(frest, frest) X(frsqest, frsqest) X(fesd, fesd) X(frds, frds) \
    X(mfspr, mfspr) X(fscrrd, fscrrd)

#define DEF_UN(name, helper) \
    static SpuV2 jit_un_##name(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d) { \
        (void)b; (void)k; (void)d; return V(spu_##helper(c->gpr[a])); }
JIT_UN_LIST(DEF_UN)
#undef DEF_UN

#define JIT_IMM_LIST(X) \
    X(ai, ai) X(sfi, sfi) X(ahi, ahi) X(sfhi, sfhi) \
    X(andi, andi) X(ori, ori) X(xori, xori) X(andbi, andbi) X(andhi, andhi) \
    X(orhi, orhi) X(orbi, orbi) X(xorhi, xorhi) X(xorbi, xorbi) \
    X(ceqi, ceqi) X(cgti, cgti) X(clgti, clgti) \
    X(shli, shli) X(shlhi, shlhi) X(roti, roti) X(rotmi, rotmi) \
    X(rotmai, rotmai) X(rothi, rothi) X(shlqbii, shlqbii) X(shlqbyi, shlqbyi) \
    X(rotqbii, rotqbii) X(rotqbyi, rotqbyi) X(rotqmbyi, rotqmbyi) \
    X(mpyi, mpyi) X(mpyui, mpyui) \
    X(ceqhi, ceqhi) X(cgthi, cgthi) X(clgthi, clgthi) \
    X(ceqbi, ceqbi) X(cgtbi, cgtbi) X(clgtbi, clgtbi) \
    X(csflt, csflt) X(cuflt, cuflt) \
    X(rothmi, rothmi) X(rotmahi, rotmahi) X(rotqmbii, rotqmbii) \
    X(cbd, cbd) X(chd, chd) X(cwd, cwd) X(cdd, cdd)

#define DEF_IMM(name, helper) \
    static SpuV2 jit_imm_##name(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d) { \
        (void)k; (void)d; return V(spu_##helper(c->gpr[a], (int32_t)b)); }
JIT_IMM_LIST(DEF_IMM)
#undef DEF_IMM

#define JIT_TRI_LIST(X) \
    X(selb, selb) X(shufb, shufb) X(mpya, mpya) \
    X(fma, fma) X(fms, fms) X(fnms, fnms)

#define DEF_TRI(name, helper) \
    static SpuV2 jit_tri_##name(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d) { \
        (void)d; return V(spu_##helper(c->gpr[a], c->gpr[b], c->gpr[k])); }
JIT_TRI_LIST(DEF_TRI)
#undef DEF_TRI

#define JIT_ACC_LIST(X) \
    X(addx, addx) X(sfx, sfx) X(cgx, cgx) X(bgx, bgx) \
    X(mpyhha, mpyhha) X(mpyhhau, mpyhhau) \
    X(dfma, dfma) X(dfms, dfms) X(dfnms, dfnms) X(dfnma, dfnma)

#define DEF_ACC(name, helper) \
    static SpuV2 jit_acc_##name(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d) { \
        (void)d; return V(spu_##helper(c->gpr[a], c->gpr[b], c->gpr[k])); }
JIT_ACC_LIST(DEF_ACC)
#undef DEF_ACC

/* Immediate-only and accumulator-immediate operations. */
static SpuV2 jit_imm_only_il(spu_context*, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{ (void)b; (void)k; (void)d; return V(spu_il((int32_t)a)); }
static SpuV2 jit_imm_only_ilh(spu_context*, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{ (void)b; (void)k; (void)d; return V(spu_ilh((uint16_t)a)); }
static SpuV2 jit_imm_only_ilhu(spu_context*, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{ (void)b; (void)k; (void)d; return V(spu_ilhu((uint16_t)a)); }
static SpuV2 jit_imm_only_ila(spu_context*, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{ (void)b; (void)k; (void)d; return V(spu_ila(a)); }
static SpuV2 jit_imm_only_fsmbi(spu_context*, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{ (void)b; (void)k; (void)d; return V(spu_fsmbi((int32_t)a)); }

static SpuV2 jit_iohl(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{ (void)k; (void)d; return V(spu_ori(c->gpr[a], (int32_t)(b & 0xFFFFu))); }

/* Local-store loads/stores. */
static SpuV2 jit_lqd(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{ (void)k; (void)d; return V(spu_ls_read128(c, c->gpr[a]._u32[0] + (uint32_t)b)); }
static SpuV2 jit_lqx(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{ (void)k; (void)d; return V(spu_ls_read128(c, c->gpr[a]._u32[0] + c->gpr[b]._u32[0])); }
static SpuV2 jit_labs(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{ (void)b; (void)k; (void)d; return V(spu_ls_read128(c, a)); }
static SpuV2 jit_stqd(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{ (void)d; spu_ls_write128(c, c->gpr[b]._u32[0] + (uint32_t)k, c->gpr[a]); return SpuV2{0, 0}; }
static SpuV2 jit_stqx(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{ (void)d; spu_ls_write128(c, c->gpr[b]._u32[0] + c->gpr[k]._u32[0], c->gpr[a]); return SpuV2{0, 0}; }
static SpuV2 jit_stabs(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{ (void)k; (void)d; spu_ls_write128(c, b, c->gpr[a]); return SpuV2{0, 0}; }

/* Channels. */
static SpuV2 jit_wrch(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{ (void)k; (void)d; spu_wrch(c, a, c->gpr[b]); return SpuV2{0, 0}; }
static SpuV2 jit_rdch(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{ (void)b; (void)k; (void)d; return V(spu_rdch(c, a)); }
static SpuV2 jit_rchcnt(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{ (void)b; (void)k; (void)d; return V(spu_pref_u32(spu_rchcnt(c, a))); }

/* Conditional-halt comparisons: preferred word result in w0. */
static SpuV2 jit_heq(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{ (void)k; (void)d; return SpuV2{(uint64_t)(c->gpr[a]._u32[0] == c->gpr[b]._u32[0]), 0}; }
static SpuV2 jit_hgt(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{ (void)k; (void)d; return SpuV2{(uint64_t)((int32_t)c->gpr[a]._u32[0] > (int32_t)c->gpr[b]._u32[0]), 0}; }
static SpuV2 jit_hlgt(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{ (void)k; (void)d; return SpuV2{(uint64_t)(c->gpr[a]._u32[0] > c->gpr[b]._u32[0]), 0}; }
static SpuV2 jit_heqi(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{ (void)k; (void)d; return SpuV2{(uint64_t)(c->gpr[a]._u32[0] == b), 0}; }
static SpuV2 jit_hgti(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{ (void)k; (void)d; return SpuV2{(uint64_t)((int32_t)c->gpr[a]._u32[0] > (int32_t)b), 0}; }
static SpuV2 jit_hlgti(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{ (void)k; (void)d; return SpuV2{(uint64_t)(c->gpr[a]._u32[0] > b), 0}; }

/* ---- op metadata ------------------------------------------------------- */
enum ArgPat : uint8_t {
    AP_NONE, AP_A, AP_AB, AP_IMM, AP_A_IMM, AP_ABC, AP_B_IMM,
    AP_LQD, AP_LQX, AP_ABS, AP_STQD, AP_STQX, AP_STABS,
    AP_CH, AP_CH_RT,
};
enum DstPat : uint8_t { DP_NONE, DP_RT, DP_RC };
struct OpDef {
    JitOpFn fn;
    ArgPat args;
    DstPat dst;
};

static OpDef g_defs[SPU_OP_COUNT];
static JitOpFn g_fn_table[SPU_OP_COUNT];
static std::once_flag g_init_once;

static void init_op_tables()
{
    auto set = [](spu_op op, JitOpFn fn, ArgPat ap, DstPat dp) {
        g_defs[op] = OpDef{fn, ap, dp};
    };
#define SET_BIN(name, helper) set(SPU_##name, jit_bin_##name, AP_AB, DP_RT);
    JIT_BIN_LIST(SET_BIN)
#undef SET_BIN
#define SET_UN(name, helper) set(SPU_##name, jit_un_##name, AP_A, DP_RT);
    JIT_UN_LIST(SET_UN)
#undef SET_UN
#define SET_IMM(name, helper) set(SPU_##name, jit_imm_##name, AP_A_IMM, DP_RT);
    JIT_IMM_LIST(SET_IMM)
#undef SET_IMM
#define SET_TRI(name, helper) set(SPU_##name, jit_tri_##name, AP_ABC, DP_RC);
    JIT_TRI_LIST(SET_TRI)
#undef SET_TRI
#define SET_ACC(name, helper) set(SPU_##name, jit_acc_##name, AP_ABC, DP_RT);
    JIT_ACC_LIST(SET_ACC)
#undef SET_ACC
    set(SPU_il, jit_imm_only_il, AP_IMM, DP_RT);
    set(SPU_ilh, jit_imm_only_ilh, AP_IMM, DP_RT);
    set(SPU_ilhu, jit_imm_only_ilhu, AP_IMM, DP_RT);
    set(SPU_ila, jit_imm_only_ila, AP_IMM, DP_RT);
    set(SPU_fsmbi, jit_imm_only_fsmbi, AP_IMM, DP_RT);
    set(SPU_iohl, jit_iohl, AP_B_IMM, DP_RT);
    set(SPU_lqd, jit_lqd, AP_LQD, DP_RT);
    set(SPU_lqx, jit_lqx, AP_LQX, DP_RT);
    set(SPU_lqa, jit_labs, AP_ABS, DP_RT);
    set(SPU_lqr, jit_labs, AP_ABS, DP_RT);
    set(SPU_stqd, jit_stqd, AP_STQD, DP_NONE);
    set(SPU_stqx, jit_stqx, AP_STQX, DP_NONE);
    set(SPU_stqa, jit_stabs, AP_STABS, DP_NONE);
    set(SPU_stqr, jit_stabs, AP_STABS, DP_NONE);
    set(SPU_wrch, jit_wrch, AP_CH_RT, DP_NONE);
    set(SPU_rdch, jit_rdch, AP_CH, DP_RT);
    set(SPU_rchcnt, jit_rchcnt, AP_CH, DP_RT);
    set(SPU_heq, jit_heq, AP_AB, DP_NONE);
    set(SPU_heqi, jit_heqi, AP_A_IMM, DP_NONE);
    set(SPU_hgt, jit_hgt, AP_AB, DP_NONE);
    set(SPU_hgti, jit_hgti, AP_A_IMM, DP_NONE);
    set(SPU_hlgt, jit_hlgt, AP_AB, DP_NONE);
    set(SPU_hlgti, jit_hlgti, AP_A_IMM, DP_NONE);
    for (int i = 0; i < SPU_OP_COUNT; ++i) g_fn_table[i] = g_defs[i].fn;
}

static void ensure_op_tables()
{
    std::call_once(g_init_once, init_op_tables);
}

/* ---- decode ------------------------------------------------------------ */
struct Decoded {
    spu_op op;
    uint8_t rt, ra, rb, rc, ch;
    int32_t imm;
    uint32_t tgt;
    uint32_t raw;
};

static int32_t sx(uint32_t v, int bits)
{
    uint32_t m = 1u << (bits - 1);
    return (int32_t)((v ^ m) - m);
}

static void decode_insn(uint32_t insn, uint32_t pc, Decoded* d)
{
    const spu_decode_ent e = spu_decode_tab[insn >> 21];
    d->op = (spu_op)e.op;
    d->raw = insn;
    d->rt = (uint8_t)(insn & 0x7F);
    d->ra = (uint8_t)((insn >> 7) & 0x7F);
    d->rb = (uint8_t)((insn >> 14) & 0x7F);
    d->rc = (uint8_t)((insn >> 21) & 0x7F);
    d->ch = (uint8_t)((insn >> 7) & 0x7F);
    d->imm = 0;
    d->tgt = 0;
    switch ((spu_decode_form)e.form) {
    case SPU_F_NONE: break;
    case SPU_F_I18:   d->imm = (int32_t)((insn >> 7) & 0x3FFFF); break;
    case SPU_F_I18LO: d->imm = (int32_t)((insn >> 7) & 0xFFFF); break;
    case SPU_F_LQA:   d->tgt = ((((insn >> 7) & 0xFFFF) << 2)) & 0x3FFF0; break;
    case SPU_F_LQR:   d->tgt = ((uint32_t)(sx((insn >> 7) & 0xFFFF, 16) * 4) + pc) & 0x3FFF0; break;
    case SPU_F_BREL:  d->tgt = ((uint32_t)(sx((insn >> 7) & 0xFFFF, 16) * 4) + pc) & 0x3FFFF; break;
    case SPU_F_BABS:  d->tgt = ((uint32_t)(sx((insn >> 7) & 0xFFFF, 16) * 4)) & 0x3FFFF; break;
    case SPU_F_I16S:  d->imm = sx((insn >> 7) & 0xFFFF, 16); break;
    case SPU_F_I16U:  d->imm = (int32_t)((insn >> 7) & 0xFFFF); break;
    case SPU_F_I10:   d->imm = sx((insn >> 14) & 0x3FF, 10); break;
    case SPU_F_I10Q:  d->imm = (int32_t)((uint32_t)sx((insn >> 14) & 0x3FF, 10) << 4); break;
    case SPU_F_I8:    d->imm = (int32_t)((insn >> 14) & 0xFF); break;
    case SPU_F_STOP:  d->imm = (int32_t)(insn & 0x3FFF); break;
    case SPU_F_I7S:   d->imm = sx(d->rb, 7); break;
    case SPU_F_I7U:   d->imm = d->rb; break;
    }
}

/* ---- AArch64 block code generation ------------------------------------- */
enum { JIT_CONTINUE = 0, JIT_STOPPED = 1 };

const uint32_t kGprOff = (uint32_t)offsetof(spu_context, gpr);
const uint32_t kPcOff = (uint32_t)offsetof(spu_context, pc);
static_assert(offsetof(spu_context, status) == offsetof(spu_context, pc) + 4,
              "spu_context status follows pc");
static_assert(offsetof(spu_context, stop_code) == offsetof(spu_context, pc) + 8,
              "spu_context stop_code follows status");

static void emit_add_const(A64Builder& b, int rd, int rn, uint32_t off)
{
    if (!off) { b.mov_reg(rd, rn); return; }
    if (off <= 0xfffu) { b.add_imm(true, rd, rn, (uint16_t)off); return; }
    b.mov_imm64(9, off);
    b.add_reg(true, rd, rn, 9);
}

static void emit_prologue(A64Builder& b)
{
    b.sub_imm(true, 31, 31, 48);
    b.str_uoff(true, 30, 31, 0);
    b.str_uoff(true, 19, 31, 8);
    b.str_uoff(true, 20, 31, 16);
    b.str_uoff(true, 22, 31, 24);
    b.str_uoff(true, 23, 31, 32);
    b.mov_reg(19, 0);                       /* x19 = spu_context* */
    emit_add_const(b, 20, 19, kGprOff);     /* x20 = ctx->gpr */
    emit_add_const(b, 23, 19, kPcOff);      /* x23 = &ctx->pc */
    b.mov_imm64(22, (uint64_t)(uintptr_t)&g_fn_table[0]);
}

static void emit_epilogue(A64Builder& b)
{
    b.ldr_uoff(true, 30, 31, 0);
    b.ldr_uoff(true, 19, 31, 8);
    b.ldr_uoff(true, 20, 31, 16);
    b.ldr_uoff(true, 22, 31, 24);
    b.ldr_uoff(true, 23, 31, 32);
    b.add_imm(true, 31, 31, 48);
    b.ret();
}

static void emit_exit_continue_imm(A64Builder& b, uint32_t next_pc)
{
    b.mov_imm32(9, next_pc);
    b.str_uoff(false, 9, 23, 0);
    b.mov_imm32(0, JIT_CONTINUE);
    emit_epilogue(b);
}

static void emit_exit_continue_reg(A64Builder& b, int wreg)
{
    b.str_uoff(false, wreg, 23, 0);
    b.mov_imm32(0, JIT_CONTINUE);
    emit_epilogue(b);
}

static void emit_exit_stop(A64Builder& b, uint32_t pc, uint32_t stop_code, uint32_t status)
{
    b.mov_imm32(9, pc);
    b.str_uoff(false, 9, 23, 0);
    b.mov_imm32(10, stop_code);
    b.str_uoff(false, 10, 23, 8);
    b.mov_imm32(10, status);
    b.str_uoff(false, 10, 23, 4);
    b.mov_imm32(0, JIT_STOPPED);
    emit_epilogue(b);
}

static void emit_store_link(A64Builder& b, uint32_t rt, uint32_t link)
{
    const uint32_t off = rt * 16u;
    b.str_uoff(true, 31, 20, off);
    b.str_uoff(true, 31, 20, off + 8);
    b.mov_imm32(10, link);
    b.str_uoff(false, 10, 20, off);
}

static void emit_set_args(A64Builder& b, ArgPat ap, const Decoded& d)
{
    b.mov_reg(0, 19);
    switch (ap) {
    case AP_NONE: break;
    case AP_A: b.mov_imm32(1, d.ra); break;
    case AP_AB: b.mov_imm32(1, d.ra); b.mov_imm32(2, d.rb); break;
    case AP_IMM: b.mov_imm32(1, (uint32_t)d.imm); break;
    case AP_A_IMM: b.mov_imm32(1, d.ra); b.mov_imm32(2, (uint32_t)d.imm); break;
    case AP_ABC: b.mov_imm32(1, d.ra); b.mov_imm32(2, d.rb); b.mov_imm32(3, d.rt); break;
    case AP_B_IMM: b.mov_imm32(1, d.rt); b.mov_imm32(2, (uint32_t)d.imm); break;
    case AP_LQD: b.mov_imm32(1, d.ra); b.mov_imm32(2, (uint32_t)d.imm); break;
    case AP_LQX: b.mov_imm32(1, d.ra); b.mov_imm32(2, d.rb); break;
    case AP_ABS: b.mov_imm32(1, d.tgt); break;
    case AP_STQD: b.mov_imm32(1, d.rt); b.mov_imm32(2, d.ra); b.mov_imm32(3, (uint32_t)d.imm); break;
    case AP_STQX: b.mov_imm32(1, d.rt); b.mov_imm32(2, d.ra); b.mov_imm32(3, d.rb); break;
    case AP_STABS: b.mov_imm32(1, d.rt); b.mov_imm32(2, d.tgt); break;
    case AP_CH: b.mov_imm32(1, d.ch); break;
    case AP_CH_RT: b.mov_imm32(1, d.ch); b.mov_imm32(2, d.rt); break;
    }
}

static void emit_helper_call(A64Builder& b, spu_op op, const OpDef& def, const Decoded& d)
{
    emit_set_args(b, def.args, d);
    b.ldr_uoff(true, 16, 22, (uint32_t)op * 8u);
    b.blr_reg(16);
}

static void emit_result_store(A64Builder& b, DstPat dp, const Decoded& d)
{
    if (dp == DP_NONE) return;
    const uint32_t r = (dp == DP_RC) ? d.rc : d.rt;
    const uint32_t off = r * 16u;
    b.str_uoff(true, 0, 20, off);
    b.str_uoff(true, 1, 20, off + 8);
}

static bool op_supported(const Decoded& d)
{
    switch (d.op) {
    case SPU_word:
    case SPU_cflts:
    case SPU_cfltu:
    case SPU_bisled:
    case SPU_iret:
        return false;
    case SPU_nop: case SPU_lnop: case SPU_sync: case SPU_dsync:
    case SPU_hbr: case SPU_hbra: case SPU_hbrr: case SPU_mtspr:
    case SPU_fscrwr:
        return true;
    case SPU_stop: case SPU_stopd:
        return true;
    case SPU_heq: case SPU_heqi: case SPU_hgt: case SPU_hgti:
    case SPU_hlgt: case SPU_hlgti:
        return g_defs[d.op].fn != nullptr;
    case SPU_bi: case SPU_bisl:
    case SPU_biz: case SPU_binz: case SPU_bihz: case SPU_bihnz:
        /* Indirect branch E/D bits toggle the interrupt-enable machinery;
         * leave those rare forms to the interpreter. */
        return (d.raw & 0xC0000u) == 0;
    default:
        if (d.op == SPU_br || d.op == SPU_bra || d.op == SPU_brsl ||
            d.op == SPU_brasl || d.op == SPU_brz || d.op == SPU_brnz ||
            d.op == SPU_brhz || d.op == SPU_brhnz)
            return true;
        return g_defs[d.op].fn != nullptr;
    }
}

static bool emit_instruction(A64Builder& b, const Decoded& d, uint32_t pc, uint32_t next)
{
    switch (d.op) {
    case SPU_nop: case SPU_lnop: case SPU_sync: case SPU_dsync:
    case SPU_hbr: case SPU_hbra: case SPU_hbrr: case SPU_mtspr:
    case SPU_fscrwr:
        return false;

    case SPU_stop: case SPU_stopd: {
        const uint32_t code = (d.op == SPU_stopd) ? 0x3FFFu : (uint32_t)d.imm;
        emit_exit_stop(b, next, code, SPU_STATUS_STOPPED_BY_STOP);
        return true;
    }

    case SPU_br: case SPU_bra:
        emit_exit_continue_imm(b, d.tgt);
        return true;
    case SPU_brsl: case SPU_brasl:
        emit_store_link(b, d.rt, next);
        emit_exit_continue_imm(b, d.tgt);
        return true;
    case SPU_brz: case SPU_brnz: case SPU_brhz: case SPU_brhnz: {
        const bool half = (d.op == SPU_brhz || d.op == SPU_brhnz);
        if (half) b.ldrh_uoff(9, 20, d.rt * 16u);
        else      b.ldr_uoff(false, 9, 20, d.rt * 16u);
        /* For brz/brhz, a nonzero condition means not taken; for brnz/brhnz,
         * a zero condition means not taken. Jump over the taken exit. */
        const bool nonzero_is_not_taken = (d.op == SPU_brz || d.op == SPU_brhz);
        const size_t to_next = b.cbz_placeholder(false, 9, nonzero_is_not_taken);
        emit_exit_continue_imm(b, d.tgt);
        b.patch_cbz(to_next, b.pos());
        emit_exit_continue_imm(b, next);
        return true;
    }
    case SPU_bi: {
        b.ldr_uoff(false, 9, 20, d.ra * 16u);
        b.mov_imm32(10, 0x3FFFCu);
        b.and_reg(false, 9, 9, 10);
        emit_exit_continue_reg(b, 9);
        return true;
    }
    case SPU_bisl: {
        b.ldr_uoff(false, 9, 20, d.ra * 16u);
        b.mov_imm32(10, 0x3FFFCu);
        b.and_reg(false, 9, 9, 10);
        emit_store_link(b, d.rt, next);
        emit_exit_continue_reg(b, 9);
        return true;
    }
    case SPU_biz: case SPU_binz: case SPU_bihz: case SPU_bihnz: {
        const bool half = (d.op == SPU_bihz || d.op == SPU_bihnz);
        const bool zero_is_taken = (d.op == SPU_biz || d.op == SPU_bihz);
        b.ldr_uoff(false, 9, 20, d.ra * 16u);
        b.mov_imm32(10, 0x3FFFCu);
        b.and_reg(false, 9, 9, 10);
        if (half) b.ldrh_uoff(10, 20, d.rt * 16u);
        else      b.ldr_uoff(false, 10, 20, d.rt * 16u);
        /* Jump to not-taken when the condition is false. */
        const size_t to_next = b.cbz_placeholder(false, 10, zero_is_taken);
        emit_exit_continue_reg(b, 9);
        b.patch_cbz(to_next, b.pos());
        emit_exit_continue_imm(b, next);
        return true;
    }
    case SPU_heq: case SPU_heqi: case SPU_hgt: case SPU_hgti:
    case SPU_hlgt: case SPU_hlgti: {
        const OpDef& def = g_defs[d.op];
        emit_helper_call(b, d.op, def, d);
        const size_t skip = b.cbz_placeholder(false, 0, false);  /* hit==0 -> continue */
        emit_exit_stop(b, pc, 0x1000u, SPU_STATUS_STOPPED_BY_HALT);
        b.patch_cbz(skip, b.pos());
        return false;
    }
    default: {
        const OpDef& def = g_defs[d.op];
        if (!def.fn) return true;       /* preflight should have rejected it */
        emit_helper_call(b, d.op, def, d);
        emit_result_store(b, def.dst, d);
        return false;
    }
    }
}

/* ---- compiled image/block cache ---------------------------------------- */
struct SpuBlock {
    std::atomic<uintptr_t> fn{0};
    std::atomic<uint8_t> state{0};      /* 0 empty, 1 compiled, 2 unsupported */
    std::atomic<uint16_t> count{0};
};

struct SpuImage {
    uint64_t fp = 0;
    uint32_t base_ls = 0;
    uint32_t size = 0;
    std::vector<uint8_t> image;
    std::unique_ptr<SpuBlock[]> blocks;
    uint32_t nwords = 0;
};

struct ImageKey {
    uint64_t fp;
    uint32_t base;
    bool operator==(const ImageKey& o) const { return fp == o.fp && base == o.base; }
};
struct ImageKeyHash {
    size_t operator()(const ImageKey& k) const {
        uint64_t x = k.fp ^ ((uint64_t)k.base * 0x9E3779B97F4A7C15ull);
        x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33;
        return (size_t)x;
    }
};

static std::mutex g_cache_lock;
static std::unordered_map<ImageKey, std::unique_ptr<SpuImage>, ImageKeyHash> g_images;
static constexpr size_t kMaxImages = 32;
static constexpr uint32_t kMaxBlockInsns = 64;

static SpuImage* get_image(spu_context* ctx)
{
    if (!ctx || !ctx->jit_size) return nullptr;
    const ImageKey key{ctx->jit_fp, ctx->jit_base_ls};
    std::lock_guard<std::mutex> lock(g_cache_lock);
    auto it = g_images.find(key);
    if (it != g_images.end()) return it->second.get();
    if (g_images.size() >= kMaxImages) return nullptr;
    if (ctx->jit_base_ls + ctx->jit_size > SPU_LS_SIZE) return nullptr;
    auto img = std::make_unique<SpuImage>();
    img->fp = ctx->jit_fp;
    img->base_ls = ctx->jit_base_ls;
    img->size = ctx->jit_size;
    img->nwords = (ctx->jit_size + 3u) / 4u;
    img->image.assign(ctx->ls + ctx->jit_base_ls, ctx->ls + ctx->jit_base_ls + ctx->jit_size);
    img->blocks = std::make_unique<SpuBlock[]>(img->nwords);
    SpuImage* raw = img.get();
    g_images.emplace(key, std::move(img));
    static std::atomic<unsigned> s_img_logs{0};
    if (s_img_logs.fetch_add(1, std::memory_order_relaxed) < 8u)
        fprintf(stderr, "[spu-jit] image fp=0x%016llX base=0x%05X size=%u\n",
                (unsigned long long)key.fp, key.base, ctx->jit_size);
    return raw;
}

static bool fetch_word(const SpuImage& img, uint32_t pc, uint32_t* out)
{
    if (pc < img.base_ls) return false;
    const uint32_t off = pc - img.base_ls;
    if ((off & 3u) || off + 4u > img.size) return false;
    const uint8_t* p = img.image.data() + off;
    *out = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
    return true;
}

static bool compile_block(const SpuImage& img, uint32_t start_pc,
                          uint32_t (*&fn_out)(spu_context*), uint16_t& count_out)
{
    A64Builder b;
    emit_prologue(b);
    uint32_t pc = start_pc;
    uint32_t count = 0;
    bool ended = false;
    while (count < kMaxBlockInsns) {
        uint32_t raw = 0;
        if (!fetch_word(img, pc, &raw)) {
            if (!count) return false;
            emit_exit_continue_imm(b, pc);
            ended = true;
            break;
        }
        Decoded d;
        decode_insn(raw, pc, &d);
        if (!op_supported(d)) {
            if (!count) return false;
            emit_exit_continue_imm(b, pc);
            ended = true;
            break;
        }
        const uint32_t next = (pc + 4u) & 0x3FFFCu;
        const bool stop = emit_instruction(b, d, pc, next);
        count++;
        if (stop) { ended = true; break; }
        pc = next;
    }
    if (!ended) emit_exit_continue_imm(b, pc);

    const size_t bytes = b.words.size() * sizeof(uint32_t);
    void* rw = nullptr;
    void* rx = nullptr;
    if (!dcps3_jit_code_claim(bytes, &rw, &rx)) return false;
    memcpy(rw, b.words.data(), bytes);
    dcps3_jit_code_commit(rx, bytes);
    fn_out = (uint32_t (*)(spu_context*))rx;
    count_out = (uint16_t)count;
    return true;
}

static SpuBlock* lookup_block(SpuImage& img, uint32_t pc)
{
    if (pc < img.base_ls) return nullptr;
    const uint32_t off = pc - img.base_ls;
    if ((off & 3u) || off + 4u > img.size) return nullptr;
    return &img.blocks[off >> 2];
}

static uint32_t (*get_block_fn(SpuImage& img, uint32_t pc))(spu_context*)
{
    SpuBlock* blk = lookup_block(img, pc);
    if (!blk) return nullptr;
    uint8_t st = blk->state.load(std::memory_order_acquire);
    if (st == 1) return (uint32_t (*)(spu_context*))blk->fn.load(std::memory_order_relaxed);
    if (st == 2) return nullptr;
    std::lock_guard<std::mutex> lock(g_cache_lock);
    st = blk->state.load(std::memory_order_relaxed);
    if (st == 1) return (uint32_t (*)(spu_context*))blk->fn.load(std::memory_order_relaxed);
    if (st == 2) return nullptr;
    uint32_t (*fn)(spu_context*) = nullptr;
    uint16_t count = 0;
    if (compile_block(img, pc, fn, count)) {
        blk->count.store(count, std::memory_order_relaxed);
        blk->fn.store((uintptr_t)fn, std::memory_order_relaxed);
        blk->state.store(1, std::memory_order_release);
        return fn;
    }
    blk->state.store(2, std::memory_order_release);
    return nullptr;
}

/* ---- dispatcher -------------------------------------------------------- */
int spu_jit_run_ctx(spu_context* ctx)
{
    ensure_op_tables();
    if (!dcps3_spu_jit_supported() || !dcps3_spu_jit_enabled()) return 0;
    if (!ctx || !ctx->jit_size || !dcps3_jit_code_available()) return 0;
    SpuImage* img = get_image(ctx);
    if (!img) return 0;

    for (;;) {
        if (!(ctx->status & SPU_STATUS_RUNNING)) return 1;
        if (spu_interp_handle_job_return(ctx)) return 1;
        const uint32_t pc = ctx->pc & 0x3FFFCu;
        uint32_t (*fn)(spu_context*) = nullptr;
        if (pc >= img->base_ls && pc - img->base_ls + 4u <= img->size)
            fn = get_block_fn(*img, pc);
        if (!fn) {
            if (spu_interp_step_once(ctx)) return 1;
            continue;
        }
        const uint32_t r = fn(ctx);
        if (r == JIT_STOPPED) {
            if (spu_interp_service_pending_event(ctx)) continue;
            return 1;
        }
    }
}

static int spu_jit_selftest_impl(char* err, size_t err_size)
{
    static const uint32_t prog[] = {
        0x40800283u, /* il   r3, 5 */
        0x40800384u, /* il   r4, 7 */
        0x18010185u, /* a    r5, r3, r4 */
        0x40808001u, /* il   r1, 0x100 */
        0x40891A02u, /* il   r2, 0x1234 */
        0x24000082u, /* stqd r2, 0(r1) */
        0x34000083u, /* lqd  r3, 0(r1) */
        0x18008185u, /* a    r5, r3, r2 */
        0x00000000u, /* stop 0 */
    };
    spu_context* ctx = (spu_context*)calloc(1, sizeof(*ctx));
    if (!ctx) {
        if (err && err_size) snprintf(err, err_size, "out of memory");
        return 0;
    }
    spu_context_init(ctx, 0);
    uint8_t* p = ctx->ls + 0x3000;
    for (uint32_t i = 0; i < sizeof(prog) / sizeof(prog[0]); ++i) {
        p[i * 4 + 0] = (uint8_t)(prog[i] >> 24);
        p[i * 4 + 1] = (uint8_t)(prog[i] >> 16);
        p[i * 4 + 2] = (uint8_t)(prog[i] >> 8);
        p[i * 4 + 3] = (uint8_t)prog[i];
    }
    ctx->image_id = -1;
    ctx->pc = 0x3000;
    ctx->status = SPU_STATUS_RUNNING;
    ctx->jit_base_ls = 0x3000;
    ctx->jit_size = (uint32_t)sizeof(prog);
    ctx->jit_fp = 0x5350554A49545345ull;  /* "SPUJITSE" */
    const int stopped = spu_jit_run_ctx(ctx);
    int ok = stopped == 1 &&
             ctx->status == SPU_STATUS_STOPPED_BY_STOP &&
             ctx->stop_code == 0 &&
             ctx->pc == 0x3000 + (uint32_t)sizeof(prog) &&
             ctx->gpr[3]._u32[0] == 0x1234u &&
             ctx->gpr[5]._u32[0] == 0x2468u &&
             ctx->ls[0x100] == 0x00 && ctx->ls[0x101] == 0x00 &&
             ctx->ls[0x102] == 0x12 && ctx->ls[0x103] == 0x34;
    if (!ok && err && err_size) {
        snprintf(err, err_size,
                 "stopped=%d status=0x%X stop=0x%X pc=0x%X r3=0x%X r5=0x%X ls=%02X%02X%02X%02X",
                 stopped, ctx->status, ctx->stop_code, ctx->pc,
                 ctx->gpr[3]._u32[0], ctx->gpr[5]._u32[0],
                 ctx->ls[0x100], ctx->ls[0x101], ctx->ls[0x102], ctx->ls[0x103]);
    }
    free(ctx);
    return ok;
}

} // namespace

extern "C" int dcps3_spu_jit_supported(void)
{
#if defined(__aarch64__) && (defined(__ANDROID__) || defined(__linux__))
    return 1;
#else
    return 0;
#endif
}

extern "C" int dcps3_spu_jit_enabled(void)
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("DCP3_SPU_JIT");
        on = !(e && *e && strcmp(e, "0") == 0);
        /* Watchpoint/coherence diagnostic knobs rely on every LS access;
         * keep the interpreter for those developer runs. */
        if (on) {
            static const char* const diag[] = {
                "SPU_LS_WATCH", "SPU_SMC_WATCH", "SPU_LS_LOWREAD", "SPU_WWS_PROBE",
            };
            for (const char* n : diag) {
                const char* v = getenv(n);
                if (v && *v && strcmp(v, "0") != 0) { on = 0; break; }
            }
        }
    }
    return on;
}

extern "C" void dcps3_spu_jit_install(void)
{
    ensure_op_tables();
    if (!dcps3_spu_jit_supported()) return;
    if (!dcps3_spu_jit_enabled()) {
        fprintf(stderr, "[spu-jit] disabled (DCP3_SPU_JIT=0 or LS diagnostic mode)\n");
        return;
    }
    char err[192] = {0};
    if (!spu_jit_selftest_impl(err, sizeof err)) {
        fprintf(stderr, "[spu-jit] selftest FAILED: %s -- keeping interpreter\n", err[0] ? err : "?");
        return;
    }
    g_spu_jit_run = spu_jit_run_ctx;
    fprintf(stderr, "[spu-jit] enabled: runtime AArch64 SPU block JIT\n");
}
