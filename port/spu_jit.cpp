#include "spu_jit.h"

#include "a64_emit.h"
#include "jit_code_mem.h"

#include "spu_context.h"
#include "spu_helpers.h"
#include "spu_interp.h"

#include <atomic>
#include <chrono>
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

alignas(16) static const uint8_t kSpuIota[16] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
};
/* shufb special-byte lookup indexed by control bits 7:5. */
alignas(16) static const uint8_t kShufbLut[16] = {
    0, 0, 0, 0, 0, 0, 0xFF, 0x80, 0, 0, 0, 0, 0, 0, 0, 0
};
/* cbd/chd/cwd/cdd patterns for positions 0..15, filled in init_op_tables(). */
alignas(16) static uint8_t s_ctl_tables[4][16][16];
/* TBL index vectors for quadword byte rotate (16 shifts) and shift (32 shifts). */
alignas(16) static uint8_t s_rotq_idx[16][16];
alignas(16) static uint8_t s_shlq_idx[32][16];
/* fsmbi byte masks for one 8-bit immediate half, in our host byte order. */
alignas(8) static uint64_t s_fsmbi8[256];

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

static int spu_chhist_enabled()
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("SPU_CHHIST");
        on = e && atoi(e) > 0;
    }
    return on;
}

/* Immediate chain table for SPU blocks. The JIT holds the table pointer in
 * callee-saved x25; chained block bodies share the caller's prologue frame. */
struct SpuChainTable {
    uint32_t base_ls;
    uint32_t size;
    std::atomic<uintptr_t>* fns;
    const uint8_t* ctl[4];
    const uint8_t* rotq_idx;
    const uint8_t* shlq_idx;
    alignas(16) uint8_t iota[16];
    alignas(16) uint8_t shufb_lut[16];
};

using SpuJitFn = uint32_t (*)(spu_context*, const SpuChainTable*);

static bool spu_chain_enabled()
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("DCP3_SPU_CHAIN");
        if (e && *e && strcmp(e, "0") == 0) on = 0;
        else {
            const char* p = getenv("SPU_JOBPROF");
            on = !(p && *p && strcmp(p, "0") != 0);
        }
    }
    return on != 0;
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

/* Channels. MFC parameter writes only latch a context field; read the two
 * synchronous status channels directly when no diagnostic histogram needs the
 * full channel trace. */
static SpuV2 jit_wrch(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{
    (void)k; (void)d;
    const u128 value = c->gpr[b];
    if (!spu_chhist_enabled()) {
        const uint32_t v = value._u32[0];
        switch (a) {
        case MFC_LSA:       c->mfc_lsa = v;        return SpuV2{0, 0};
        case MFC_EAH:       c->mfc_eah = v;        return SpuV2{0, 0};
        case MFC_EAL:       c->mfc_eal = v;        return SpuV2{0, 0};
        case MFC_Size:      c->mfc_size = v;       return SpuV2{0, 0};
        case MFC_TagID:     c->mfc_tag = v & 0x1F; return SpuV2{0, 0};
        case MFC_WrTagMask: c->mfc_tag_mask = v;   return SpuV2{0, 0};
        default: break;
        }
    }
    spu_wrch(c, a, value);
    return SpuV2{0, 0};
}
static SpuV2 jit_rdch(spu_context* c, uint32_t a, uint32_t b, uint32_t k, uint32_t d)
{
    (void)b; (void)k; (void)d;
    if (!spu_chhist_enabled() && !c->stop_request) {
        switch (a) {
        case MFC_RdTagStat:    return V(spu_make_preferred_u32(c->mfc_tag_status));
        case MFC_RdAtomicStat: return V(spu_make_preferred_u32(c->atomic_stat));
        case MFC_RdTagMask:    return V(spu_make_preferred_u32(c->mfc_tag_mask));
        case SPU_RdEventMask:  return V(spu_make_preferred_u32(c->event_mask));
        case SPU_RdMachStat:   return V(spu_make_preferred_u32(c->int_enable & 1u));
        default: break;
        }
    }
    return V(spu_rdch(c, a));
}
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
    for (int pos = 0; pos < 16; ++pos) {
        const u128 v0 = spu_cbd_pos(pos);
        const u128 v1 = spu_chd_pos(pos);
        const u128 v2 = spu_cwd_pos(pos);
        const u128 v3 = spu_cdd_pos(pos);
        memcpy(&s_ctl_tables[0][pos][0], &v0, 16);
        memcpy(&s_ctl_tables[1][pos][0], &v1, 16);
        memcpy(&s_ctl_tables[2][pos][0], &v2, 16);
        memcpy(&s_ctl_tables[3][pos][0], &v3, 16);
    }
    for (int sh = 0; sh < 16; ++sh) {
        for (int j = 0; j < 16; ++j)
            s_rotq_idx[sh][j] = (uint8_t)((((j ^ 3) + sh) & 0x0F) ^ 3);
    }
    for (int sh = 0; sh < 32; ++sh) {
        for (int j = 0; j < 16; ++j)
            s_shlq_idx[sh][j] = (uint8_t)(((j ^ 3) + sh) ^ 3);
    }
    for (unsigned v = 0; v < 256; ++v) {
        uint64_t r = 0;
        for (int i = 0; i < 8; ++i) {
            if ((v >> (7 - i)) & 1u) {
                const int host = (i & ~3) | (3 - (i & 3));
                r |= (uint64_t)0xFFu << (host * 8);
            }
        }
        s_fsmbi8[v] = r;
    }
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
const uint32_t kStatusOff = (uint32_t)offsetof(spu_context, status);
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

constexpr uint32_t kSpuLocalLoopBudget = 256;
/* Inline helpers for the SPU JIT. GPR values live in ctx->gpr[r] as host-LE
 * u128 words; NEON loads/stores use q0-q7 as scratch and preserve SPU's lane
 * semantics exactly. LS accesses bypass the helper's diagnostic gates; the JIT
 * is disabled whenever any SPU_LS_WATCH/SMC/PROBE diagnostic is configured
 * (dcps3_spu_jit_enabled), so these are the same gates the helper would see. */
static bool emit_vec_const_movi(A64Builder& b, int vd, uint32_t v, int esize)
{
    if (esize == 0) {
        b.neon_movi(vd, v & 0xFFu, 0xE, false);   /* 16B */
        return true;
    }
    const int shifts = esize == 1 ? 2 : 4;
    const uint32_t lane_mask = esize == 1 ? 0xFFFFu : 0xFFFFFFFFu;
    const uint32_t x = v & lane_mask;
    for (int shift = 0; shift < shifts; shift++) {
        const uint32_t mask = 0xFFu << (shift * 8);
        const int cmode = (esize == 1 ? 8 : 0) + shift * 2;
        if (!(x & ~mask)) {
            b.neon_movi(vd, (x >> (shift * 8)) & 0xFFu, cmode, false);
            return true;
        }
        const uint32_t inv = (~x) & lane_mask;
        if (!(inv & ~mask)) {
            b.neon_movi(vd, (inv >> (shift * 8)) & 0xFFu, cmode, true);
            return true;
        }
    }
    return false;
}

static void emit_vec_const(A64Builder& b, int vd, uint32_t v, int esize)
{
    if (emit_vec_const_movi(b, vd, v, esize)) return;
    b.mov_imm32(9, v);
    b.neon_dup(vd, 9, esize);
}

static void emit_gpr_load(A64Builder& b, int vd, uint32_t reg)
{
    b.ldr_q(vd, 20, reg * 16u);
}

static void emit_gpr_store(A64Builder& b, int vd, uint32_t reg)
{
    b.str_q(vd, 20, reg * 16u);
}

static void emit_add_imm_words(A64Builder& b, int rd, int rn, int32_t imm)
{
    if (imm == 0) return;
    const uint32_t u = (uint32_t)imm;
    if (imm > 0 && imm <= 0xfff) {
        b.add_imm(false, rd, rn, (uint16_t)imm);
    } else if (imm < 0 && -imm <= 0xfff) {
        b.sub_imm(false, rd, rn, (uint16_t)(-imm));
    } else {
        b.mov_imm32(11, u);
        b.add_reg(false, rd, rn, 11);
    }
}

/* Compute the masked LS address for a load/store into x9. */
static void emit_ls_addr_imm(A64Builder& b, uint32_t ra, int32_t imm)
{
    b.ldr_uoff(false, 9, 20, ra * 16u);
    emit_add_imm_words(b, 9, 9, imm);
    b.and_imm32(9, 9, 0x3FFF0u);
    b.add_reg(true, 9, 21, 9);
}

static void emit_ls_addr_reg(A64Builder& b, uint32_t ra, uint32_t rb)
{
    b.ldr_uoff(false, 9, 20, ra * 16u);
    b.ldr_uoff(false, 10, 20, rb * 16u);
    b.add_reg(false, 9, 9, 10);
    b.and_imm32(9, 9, 0x3FFF0u);
    b.add_reg(true, 9, 21, 9);
}

static void emit_ls_addr_abs(A64Builder& b, uint32_t ls)
{
    ls &= 0x3FFF0u;
    if (ls <= 0xFFFu) {
        b.add_imm(true, 9, 21, (uint16_t)ls);
        return;
    }
    b.mov_imm32(9, ls);
    b.add_reg(true, 9, 21, 9);
}

static void emit_shift_zero(A64Builder& b, uint32_t rt, bool half)
{
    b.mov_imm32(9, 0);
    b.neon_dup(0, 9, half ? 1 : 2);
    emit_gpr_store(b, 0, rt);
}

static void emit_spu_iota(A64Builder& b, int vd)
{
    b.ldr_q(vd, 25, (uint32_t)offsetof(SpuChainTable, iota));
}

/* Byte permute from SPU-order indices in `idx`, matching spu__perm. */
static void emit_spu_perm(A64Builder& b, int src, int idx, int dst)
{
    b.neon_rev32(idx, idx);
    emit_vec_const(b, 5, 3, 0);
    b.neon_eor(idx, idx, 5);
    b.neon_tbl1(dst, src, idx);
}

static void emit_spu_qbyte_shift(A64Builder& b, const Decoded& d, bool rot,
                                 bool bi, bool immediate)
{
    emit_gpr_load(b, 0, d.ra);
    const uint32_t table_off = rot ? (uint32_t)offsetof(SpuChainTable, rotq_idx)
                                   : (uint32_t)offsetof(SpuChainTable, shlq_idx);
    if (immediate) {
        uint32_t sh = (uint32_t)d.imm & 0x1Fu;
        if (rot) sh &= 0x0Fu;
        b.ldr_uoff(true, 10, 25, table_off);
        b.ldr_q(1, 10, sh * 16u);
    } else {
        b.ldr_uoff(false, 9, 20, d.rb * 16u);
        if (bi) b.lsr_imm(false, 9, 9, 3);
        b.and_imm32(9, 9, rot ? 0x0Fu : 0x1Fu);
        b.ldr_uoff(true, 10, 25, table_off);
        b.lsl_imm(true, 9, 9, 4);
        b.add_reg(true, 10, 10, 9);
        b.ldr_q(1, 10, 0);
    }
    b.neon_tbl1(0, 0, 1);
    emit_gpr_store(b, 0, d.rt);
}

static void emit_ctl_lookup(A64Builder& b, int kind, uint32_t rdst)
{
    b.mov_imm32(10, 0x0Fu);
    b.and_reg(false, 9, 9, 10);
    b.lsl_imm(true, 9, 9, 4);
    b.ldr_uoff(true, 10, 25, (uint32_t)offsetof(SpuChainTable, ctl) + (uint32_t)kind * 8u);
    b.add_reg(true, 9, 10, 9);
    b.ldr_q(0, 9, 0);
    emit_gpr_store(b, 0, rdst);
}

static void emit_spu_fsmbi(A64Builder& b, const Decoded& d)
{
    b.mov_imm32(9, (uint32_t)d.imm & 0xFFFFu);
    b.lsr_imm(false, 10, 9, 8);
    b.mov_imm32(12, 0xFFu);
    b.and_reg(false, 11, 9, 12);
    b.mov_imm64(13, (uint64_t)(uintptr_t)&s_fsmbi8[0]);
    b.lsl_imm(true, 10, 10, 3);
    b.lsl_imm(true, 11, 11, 3);
    b.add_reg(true, 10, 13, 10);
    b.add_reg(true, 11, 13, 11);
    b.ldr_uoff(true, 9, 10, 0);
    b.ldr_uoff(true, 12, 11, 0);
    b.add_imm(true, 14, 20, (uint16_t)(d.rt * 16u));
    b.str_uoff(true, 9, 14, 0);
    b.str_uoff(true, 12, 14, 8);
}

/* Bit-level quadword immediate shifts operate on the whole 128-bit value. */
static void emit_spu_bit_quad_imm(A64Builder& b, const Decoded& d, int kind)
{
    uint32_t sh = (kind == 2) ? (0u - (uint32_t)d.imm) : (uint32_t)d.imm;
    sh &= 7u;
    if (!sh) {
        if (d.rt != d.ra) {
            emit_gpr_load(b, 0, d.ra);
            emit_gpr_store(b, 0, d.rt);
        }
        return;
    }
    const uint32_t src = d.ra * 16u;
    const uint32_t dst = d.rt * 16u;
    b.ldr_uoff(true, 9, 20, src);
    b.ldr_uoff(true, 10, 20, src + 8);
    b.ror_imm(true, 9, 9, 32);
    b.ror_imm(true, 10, 10, 32);
    if (kind == 0) {                 /* shlqbii */
        b.lsl_imm(true, 11, 9, sh);
        b.lsr_imm(true, 12, 10, 64 - sh);
        b.orr_reg(true, 11, 11, 12);
        b.lsl_imm(true, 12, 10, sh);
    } else if (kind == 1) {          /* rotqbii */
        b.lsl_imm(true, 11, 9, sh);
        b.lsr_imm(true, 12, 10, 64 - sh);
        b.orr_reg(true, 11, 11, 12);
        b.lsl_imm(true, 12, 10, sh);
        b.lsr_imm(true, 13, 9, 64 - sh);
        b.orr_reg(true, 12, 12, 13);
    } else {                         /* rotqmbii */
        b.lsr_imm(true, 11, 9, sh);
        b.lsr_imm(true, 12, 10, sh);
        b.lsl_imm(true, 13, 9, 64 - sh);
        b.orr_reg(true, 12, 12, 13);
    }
    b.ror_imm(true, 11, 11, 32);
    b.ror_imm(true, 12, 12, 32);
    b.str_uoff(true, 11, 20, dst);
    b.str_uoff(true, 12, 20, dst + 8);
}

/* Return true when the op was emitted inline. */
static bool emit_inline_common(A64Builder& b, const Decoded& d)
{
    switch (d.op) {
    case SPU_il:
    case SPU_ilhu:
    case SPU_ila: {
        uint32_t v = (uint32_t)d.imm;
        if (d.op == SPU_ila) v &= 0x3FFFFu;
        else if (d.op == SPU_ilhu) v = (v & 0xFFFFu) << 16;
        emit_vec_const(b, 0, v, 2);
        emit_gpr_store(b, 0, d.rt);
        return true;
    }
    case SPU_ilh: {
        emit_vec_const(b, 0, (uint32_t)d.imm & 0xFFFFu, 1);
        emit_gpr_store(b, 0, d.rt);
        return true;
    }

    /* Binary lane arithmetic. */
    case SPU_a: case SPU_sf: case SPU_ah: case SPU_sfh: {
        const int esize = (d.op == SPU_ah || d.op == SPU_sfh) ? 1 : 2;
        emit_gpr_load(b, 0, d.ra);
        emit_gpr_load(b, 1, d.rb);
        if (d.op == SPU_a || d.op == SPU_ah) b.neon_add(0, 0, 1, esize);
        else b.neon_sub(0, 1, 0, esize);
        emit_gpr_store(b, 0, d.rt);
        return true;
    }
    case SPU_ai: case SPU_sfi: case SPU_ahi: case SPU_sfhi: {
        const int esize = (d.op == SPU_ahi || d.op == SPU_sfhi) ? 1 : 2;
        emit_gpr_load(b, 0, d.ra);
        emit_vec_const(b, 1, (uint32_t)d.imm, esize);
        if (d.op == SPU_ai || d.op == SPU_ahi) b.neon_add(0, 0, 1, esize);
        else b.neon_sub(0, 1, 0, esize);
        emit_gpr_store(b, 0, d.rt);
        return true;
    }
    case SPU_addx: case SPU_sfx: {
        emit_gpr_load(b, 0, d.ra);
        emit_gpr_load(b, 1, d.rb);
        emit_gpr_load(b, 2, d.rt);
        emit_vec_const(b, 3, 1u, 2);
        b.neon_and(2, 2, 3);
        if (d.op == SPU_sfx) b.neon_mvn(0, 0);
        b.neon_add(0, 0, 1, 2);
        b.neon_add(0, 0, 2, 2);
        emit_gpr_store(b, 0, d.rt);
        return true;
    }
    case SPU_cg: case SPU_bg: {
        emit_gpr_load(b, 0, d.ra);
        emit_gpr_load(b, 1, d.rb);
        if (d.op == SPU_cg) {
            b.neon_add(1, 0, 1, 2);
            b.neon_cmhi(2, 0, 1, 2);       /* a > a+b */
        } else {
            b.neon_cmhi(2, 1, 0, 2);       /* b > a */
            b.neon_cmeq(3, 0, 1, 2);       /* b == a */
            b.neon_orr(2, 2, 3);
        }
        emit_vec_const(b, 3, 1u, 2);
        b.neon_and(0, 2, 3);
        emit_gpr_store(b, 0, d.rt);
        return true;
    }
    case SPU_cgx: case SPU_bgx: {
        emit_gpr_load(b, 0, d.ra);
        emit_gpr_load(b, 1, d.rb);
        emit_gpr_load(b, 2, d.rt);
        emit_vec_const(b, 3, 1u, 2);
        b.neon_and(2, 2, 3);
        if (d.op == SPU_cgx) {
            b.neon_add(4, 0, 1, 2);        /* s = a + b */
            b.neon_cmhi(5, 0, 4, 2);      /* a > s */
        } else {
            b.neon_mvn(4, 0);
            b.neon_add(4, 1, 4, 2);        /* s = b + ~a */
            b.neon_cmhi(5, 1, 4, 2);      /* b > s */
        }
        b.neon_add(6, 4, 2, 2);
        b.neon_cmhi(7, 4, 6, 2);
        b.neon_orr(5, 5, 7);
        emit_vec_const(b, 6, 1u, 2);
        b.neon_and(0, 5, 6);
        emit_gpr_store(b, 0, d.rt);
        return true;
    }
    case SPU_iohl:
    case SPU_andi: case SPU_ori: case SPU_xori: {
        uint32_t v = (d.op == SPU_iohl) ? ((uint32_t)d.imm & 0xFFFFu) : (uint32_t)d.imm;
        const uint32_t src = (d.op == SPU_iohl) ? d.rt : d.ra;
        emit_gpr_load(b, 0, src);
        emit_vec_const(b, 1, v, 2);
        if (d.op == SPU_andi) b.neon_and(0, 0, 1);
        else if (d.op == SPU_xori) b.neon_eor(0, 0, 1);
        else b.neon_orr(0, 0, 1);
        emit_gpr_store(b, 0, d.rt);
        return true;
    }
    case SPU_andbi: case SPU_orbi: case SPU_xorbi:
    case SPU_andhi: case SPU_orhi: case SPU_xorhi: {
        const bool half = (d.op == SPU_andhi || d.op == SPU_orhi || d.op == SPU_xorhi);
        emit_gpr_load(b, 0, d.ra);
        emit_vec_const(b, 1, (uint32_t)d.imm & (half ? 0xFFFFu : 0xFFu), half ? 1 : 0);
        if (d.op == SPU_andbi || d.op == SPU_andhi) b.neon_and(0, 0, 1);
        else if (d.op == SPU_xorbi || d.op == SPU_xorhi) b.neon_eor(0, 0, 1);
        else b.neon_orr(0, 0, 1);
        emit_gpr_store(b, 0, d.rt);
        return true;
    }
    case SPU_and: case SPU_or: case SPU_xor: case SPU_nand:
    case SPU_nor: case SPU_andc: case SPU_orc: case SPU_eqv: {
        emit_gpr_load(b, 0, d.ra);
        emit_gpr_load(b, 1, d.rb);
        switch (d.op) {
        case SPU_and: b.neon_and(0, 0, 1); break;
        case SPU_or: b.neon_orr(0, 0, 1); break;
        case SPU_xor: b.neon_eor(0, 0, 1); break;
        case SPU_nand: b.neon_and(0, 0, 1); b.neon_mvn(0, 0); break;
        case SPU_nor: b.neon_orr(0, 0, 1); b.neon_mvn(0, 0); break;
        case SPU_andc: b.neon_bic(0, 0, 1); break;
        case SPU_orc: b.neon_orn(0, 0, 1); break;
        case SPU_eqv: b.neon_eor(0, 0, 1); b.neon_mvn(0, 0); break;
        default: break;
        }
        emit_gpr_store(b, 0, d.rt);
        return true;
    }

    /* Comparisons. */
    case SPU_ceq: case SPU_ceqh: case SPU_ceqb:
    case SPU_cgt: case SPU_cgth: case SPU_cgtb:
    case SPU_clgt: case SPU_clgth: case SPU_clgtb: {
        int esize = (d.op == SPU_ceq || d.op == SPU_cgt || d.op == SPU_clgt) ? 2 :
                    (d.op == SPU_ceqh || d.op == SPU_cgth || d.op == SPU_clgth) ? 1 : 0;
        emit_gpr_load(b, 0, d.ra);
        emit_gpr_load(b, 1, d.rb);
        if (d.op == SPU_ceq || d.op == SPU_ceqh || d.op == SPU_ceqb) b.neon_cmeq(0, 0, 1, esize);
        else if (d.op == SPU_cgt || d.op == SPU_cgth || d.op == SPU_cgtb) b.neon_cmgt(0, 0, 1, esize);
        else b.neon_cmhi(0, 0, 1, esize);
        emit_gpr_store(b, 0, d.rt);
        return true;
    }
    case SPU_ceqi: case SPU_cgti: case SPU_clgti:
    case SPU_ceqhi: case SPU_cgthi: case SPU_clgthi:
    case SPU_ceqbi: case SPU_cgtbi: case SPU_clgtbi: {
        const bool is32 = (d.op == SPU_ceqi || d.op == SPU_cgti || d.op == SPU_clgti);
        const bool is16 = (d.op == SPU_ceqhi || d.op == SPU_cgthi || d.op == SPU_clgthi);
        const int esize = is32 ? 2 : (is16 ? 1 : 0);
        emit_gpr_load(b, 0, d.ra);
        emit_vec_const(b, 1, (uint32_t)d.imm & (is32 ? 0xFFFFFFFFu : is16 ? 0xFFFFu : 0xFFu), esize);
        if (d.op == SPU_ceqi || d.op == SPU_ceqhi || d.op == SPU_ceqbi) b.neon_cmeq(0, 0, 1, esize);
        else if (d.op == SPU_cgti || d.op == SPU_cgthi || d.op == SPU_cgtbi) b.neon_cmgt(0, 0, 1, esize);
        else b.neon_cmhi(0, 0, 1, esize);
        emit_gpr_store(b, 0, d.rt);
        return true;
    }
    /* Quadword byte shifts and rotates. */
    case SPU_rotqby: case SPU_shlqby:
        emit_spu_qbyte_shift(b, d, d.op == SPU_rotqby, false, false);
        return true;
    case SPU_rotqbybi: case SPU_shlqbybi:
        emit_spu_qbyte_shift(b, d, d.op == SPU_rotqbybi, true, false);
        return true;
    case SPU_rotqbyi: case SPU_shlqbyi:
        emit_spu_qbyte_shift(b, d, d.op == SPU_rotqbyi, false, true);
        return true;
    case SPU_rotqmby: case SPU_rotqmbybi: {
        /* right shift by (0 - b) & 0x1F bytes; no final 0..15 mask. */
        emit_gpr_load(b, 0, d.ra);
        emit_spu_iota(b, 1);
        b.ldr_uoff(false, 9, 20, d.rb * 16u);
        if (d.op == SPU_rotqmbybi) b.lsr_imm(false, 9, 9, 3);
        b.and_imm32(9, 9, 0x1Fu);
        b.mov_imm32(10, 0u);
        b.sub_reg(false, 9, 10, 9);
        b.and_imm32(9, 9, 0x1Fu);
        b.neon_dup(2, 9, 0);
        b.neon_sub(1, 1, 2, 0);
        emit_spu_perm(b, 0, 1, 0);
        emit_gpr_store(b, 0, d.rt);
        return true;
    }
    case SPU_rotqmbyi: {
        emit_gpr_load(b, 0, d.ra);
        emit_spu_iota(b, 1);
        uint32_t sh = (0u - ((uint32_t)d.imm & 0x1Fu)) & 0x1Fu;
        if (sh) {
            emit_vec_const(b, 2, sh, 0);
            b.neon_sub(1, 1, 2, 0);
        }
        emit_spu_perm(b, 0, 1, 0);
        emit_gpr_store(b, 0, d.rt);
        return true;
    }

    case SPU_shufb: {
        emit_gpr_load(b, 0, d.ra);
        emit_gpr_load(b, 1, d.rb);
        emit_gpr_load(b, 2, d.rt);      /* RRR third source */
        /* Host byte j stores SPU byte j^3 and SPU byte s lives at host s^3, so
         * the host-order TBL index is (c & 0x1f) ^ 3. */
        emit_vec_const(b, 3, 0x1Fu, 0);
        b.neon_and(4, 2, 3);
        emit_vec_const(b, 3, 3u, 0);
        b.neon_eor(4, 4, 3);
        b.neon_tbl2(4, 0, 4);           /* r = tbl({a,b}, (c & 0x1f) ^ 3) */
        b.ldr_q(3, 25, (uint32_t)offsetof(SpuChainTable, shufb_lut));
        b.neon_ushr(5, 2, 5);           /* control bits 7:5 */
        b.neon_tbl1(6, 3, 5);           /* special byte */
        b.neon_sshr(5, 2, 7);           /* 0xFF for control bit 7 */
        b.neon_bsl(5, 6, 4);            /* special where bit 7 set, else r */
        emit_gpr_store(b, 5, d.rc);
        return true;
    }

    case SPU_selb: {
        emit_gpr_load(b, 0, d.ra);
        emit_gpr_load(b, 1, d.rb);
        emit_gpr_load(b, 2, d.rt);   /* RRR third source is rt; dest is rc */
        b.neon_bic(3, 0, 2);         /* a & ~c */
        b.neon_and(4, 1, 2);         /* b & c  */
        b.neon_orr(0, 3, 4);
        emit_gpr_store(b, 0, d.rc);
        return true;
    }

    case SPU_fsmbi:
        emit_spu_fsmbi(b, d);
        return true;
    case SPU_shlqbii:
        emit_spu_bit_quad_imm(b, d, 0);
        return true;
    case SPU_rotqbii:
        emit_spu_bit_quad_imm(b, d, 1);
        return true;
    case SPU_rotqmbii:
        emit_spu_bit_quad_imm(b, d, 2);
        return true;
    case SPU_xsbh: case SPU_xshw: {
        const int esize = (d.op == SPU_xsbh) ? 1 : 2;
        const int shift = (esize == 1) ? 8 : 16;
        emit_gpr_load(b, 0, d.ra);
        emit_vec_const(b, 1, (uint32_t)shift, esize);
        b.neon_sshl(0, 0, 1, esize);
        emit_vec_const(b, 1, (uint32_t)-shift, esize);
        b.neon_sshl(0, 0, 1, esize);
        emit_gpr_store(b, 0, d.rt);
        return true;
    }
    case SPU_clz:
        emit_gpr_load(b, 0, d.ra);
        b.neon_clz(0, 0);
        emit_gpr_store(b, 0, d.rt);
        return true;

    /* Immediate shifts/rotates. */
    case SPU_shli: case SPU_shlhi: {
        const bool half = (d.op == SPU_shlhi);
        const uint32_t sh = (uint32_t)d.imm & (half ? 0x1Fu : 0x3Fu);
        if (sh > (half ? 15u : 31u)) { emit_shift_zero(b, d.rt, half); return true; }
        emit_gpr_load(b, 0, d.ra);
        if (sh) {
            emit_vec_const(b, 1, sh, half ? 1 : 2);
            b.neon_ushl(0, 0, 1, half ? 1 : 2);
        }
        emit_gpr_store(b, 0, d.rt);
        return true;
    }
    case SPU_roti: case SPU_rothi: {
        const bool half = (d.op == SPU_rothi);
        const uint32_t sh = (uint32_t)d.imm & (half ? 0xFu : 0x1Fu);
        emit_gpr_load(b, 0, d.ra);
        if (sh) {
            emit_vec_const(b, 1, sh, half ? 1 : 2);
            b.neon_ushl(2, 0, 1, half ? 1 : 2);
            emit_vec_const(b, 1, (uint32_t)((int32_t)sh - (int32_t)(half ? 16 : 32)), half ? 1 : 2);
            b.neon_ushl(1, 0, 1, half ? 1 : 2);
            b.neon_orr(0, 2, 1);
        }
        emit_gpr_store(b, 0, d.rt);
        return true;
    }
    case SPU_rotmi: case SPU_rothmi:
    case SPU_rotmai: case SPU_rotmahi: {
        const bool half = (d.op == SPU_rothmi || d.op == SPU_rotmahi);
        const bool arith = (d.op == SPU_rotmai || d.op == SPU_rotmahi);
        const uint32_t sh = (0u - (uint32_t)d.imm) & (half ? 0x1Fu : 0x3Fu);
        if (sh > (half ? 15u : 31u)) {
            if (!arith) { emit_shift_zero(b, d.rt, half); return true; }
            /* arithmetic right by more than the lane width: replicate sign */
            emit_gpr_load(b, 0, d.ra);
            emit_vec_const(b, 1, (uint32_t)(int32_t)(-(int32_t)(half ? 16 : 32)), half ? 1 : 2);
            b.neon_sshl(0, 0, 1, half ? 1 : 2);
            emit_gpr_store(b, 0, d.rt);
            return true;
        }
        emit_gpr_load(b, 0, d.ra);
        if (sh) {
            emit_vec_const(b, 1, (uint32_t)(-(int32_t)sh), half ? 1 : 2);
            if (arith) b.neon_sshl(0, 0, 1, half ? 1 : 2);
            else b.neon_ushl(0, 0, 1, half ? 1 : 2);
        }
        emit_gpr_store(b, 0, d.rt);
        return true;
    }

    /* Variable per-lane shifts and rotates. */
    case SPU_shl: case SPU_shlh: {
        const bool half = (d.op == SPU_shlh);
        emit_gpr_load(b, 0, d.ra);
        emit_gpr_load(b, 1, d.rb);
        emit_vec_const(b, 2, half ? 0x1Fu : 0x3Fu, half ? 1 : 2);
        b.neon_and(1, 1, 2);
        b.neon_ushl(0, 0, 1, half ? 1 : 2);
        emit_gpr_store(b, 0, d.rt);
        return true;
    }
    case SPU_rot: case SPU_roth: {
        const bool half = (d.op == SPU_roth);
        emit_gpr_load(b, 0, d.ra);
        emit_gpr_load(b, 1, d.rb);
        emit_vec_const(b, 2, half ? 0x0Fu : 0x1Fu, half ? 1 : 2);
        b.neon_and(1, 1, 2);
        emit_vec_const(b, 2, half ? 16u : 32u, half ? 1 : 2);
        b.neon_sub(2, 1, 2, half ? 1 : 2);
        b.neon_ushl(3, 0, 1, half ? 1 : 2);
        b.neon_ushl(4, 0, 2, half ? 1 : 2);
        b.neon_orr(0, 3, 4);
        emit_gpr_store(b, 0, d.rt);
        return true;
    }
    case SPU_rotm: case SPU_rotma: case SPU_rothm: case SPU_rotmah: {
        const bool half = (d.op == SPU_rothm || d.op == SPU_rotmah);
        const bool arith = (d.op == SPU_rotma || d.op == SPU_rotmah);
        const int esize = half ? 1 : 2;
        emit_gpr_load(b, 0, d.ra);
        emit_gpr_load(b, 1, d.rb);
        emit_vec_const(b, 2, 0u, esize);
        b.neon_sub(1, 2, 1, esize);                 /* -b */
        emit_vec_const(b, 2, half ? 0x1Fu : 0x3Fu, esize);
        b.neon_and(1, 1, 2);
        emit_vec_const(b, 2, 0u, esize);
        b.neon_sub(1, 2, 1, esize);                 /* -((-b)&mask) */
        if (arith) b.neon_sshl(0, 0, 1, esize);
        else b.neon_ushl(0, 0, 1, esize);
        emit_gpr_store(b, 0, d.rt);
        return true;
    }

    /* Generate-control patterns cbd/chd/cwd/cdd (immediate index) and
     * cbx/chx/cwx/cdx (register index). */
    case SPU_cbd: case SPU_chd: case SPU_cwd: case SPU_cdd: {
        int kind = (d.op == SPU_cbd) ? 0 : (d.op == SPU_chd) ? 1 : (d.op == SPU_cwd) ? 2 : 3;
        b.ldr_uoff(false, 9, 20, d.ra * 16u);
        emit_add_imm_words(b, 9, 9, d.imm);
        emit_ctl_lookup(b, kind, d.rt);
        return true;
    }
    case SPU_cbx: case SPU_chx: case SPU_cwx: case SPU_cdx: {
        int kind = (d.op == SPU_cbx) ? 0 : (d.op == SPU_chx) ? 1 : (d.op == SPU_cwx) ? 2 : 3;
        b.ldr_uoff(false, 9, 20, d.ra * 16u);
        b.ldr_uoff(false, 10, 20, d.rb * 16u);
        b.add_reg(false, 9, 9, 10);
        emit_ctl_lookup(b, kind, d.rt);
        return true;
    }

    /* Local-store loads and stores: direct 16-byte SPU LS access. */
    case SPU_lqd: {
        emit_ls_addr_imm(b, d.ra, d.imm);
        b.ldr_q(0, 9, 0);
        b.neon_rev32(0, 0);
        emit_gpr_store(b, 0, d.rt);
        return true;
    }
    case SPU_lqx: {
        emit_ls_addr_reg(b, d.ra, d.rb);
        b.ldr_q(0, 9, 0);
        b.neon_rev32(0, 0);
        emit_gpr_store(b, 0, d.rt);
        return true;
    }
    case SPU_lqa: case SPU_lqr: {
        emit_ls_addr_abs(b, d.tgt);
        b.ldr_q(0, 9, 0);
        b.neon_rev32(0, 0);
        emit_gpr_store(b, 0, d.rt);
        return true;
    }
    case SPU_stqd: {
        emit_gpr_load(b, 0, d.rt);
        b.neon_rev32(0, 0);
        emit_ls_addr_imm(b, d.ra, d.imm);
        b.str_q(0, 9, 0);
        return true;
    }
    case SPU_stqx: {
        emit_gpr_load(b, 0, d.rt);
        b.neon_rev32(0, 0);
        emit_ls_addr_reg(b, d.ra, d.rb);
        b.str_q(0, 9, 0);
        return true;
    }
    case SPU_stqa: case SPU_stqr: {
        emit_gpr_load(b, 0, d.rt);
        b.neon_rev32(0, 0);
        emit_ls_addr_abs(b, d.tgt);
        b.str_q(0, 9, 0);
        return true;
    }
    default:
        return false;
    }
}


static void emit_prologue(A64Builder& b)
{
    b.sub_imm(true, 31, 31, 64);
    b.str_uoff(true, 30, 31, 0);
    b.str_uoff(true, 19, 31, 8);
    b.str_uoff(true, 20, 31, 16);
    b.str_uoff(true, 22, 31, 24);
    b.str_uoff(true, 23, 31, 32);
    b.str_uoff(true, 24, 31, 40);
    b.str_uoff(true, 21, 31, 48);
    b.str_uoff(true, 25, 31, 56);
    b.mov_reg(25, 1);                       /* x25 = SpuChainTable* */
    b.mov_imm32(24, kSpuLocalLoopBudget);   /* x24 = local-loop budget */
    b.mov_reg(19, 0);                       /* x19 = spu_context* */
    emit_add_const(b, 20, 19, kGprOff);     /* x20 = ctx->gpr */
    emit_add_const(b, 23, 19, kPcOff);      /* x23 = &ctx->pc */
    b.mov_imm64(22, (uint64_t)(uintptr_t)&g_fn_table[0]);
    emit_add_const(b, 9, 19, (uint32_t)offsetof(spu_context, ls));
    b.ldr_uoff(true, 21, 9, 0);             /* x21 = ctx->ls */
}

static void emit_epilogue(A64Builder& b)
{
    b.ldr_uoff(true, 30, 31, 0);
    b.ldr_uoff(true, 19, 31, 8);
    b.ldr_uoff(true, 20, 31, 16);
    b.ldr_uoff(true, 22, 31, 24);
    b.ldr_uoff(true, 23, 31, 32);
    b.ldr_uoff(true, 24, 31, 40);
    b.ldr_uoff(true, 21, 31, 48);
    b.ldr_uoff(true, 25, 31, 56);
    b.add_imm(true, 31, 31, 64);
    b.ret();
}

static void emit_exit_continue_nolink(A64Builder& b, uint32_t next_pc)
{
    b.mov_imm32(9, next_pc);
    b.str_uoff(false, 9, 23, 0);
    b.mov_imm32(0, JIT_CONTINUE);
    emit_epilogue(b);
}

static void emit_chain_lookup(A64Builder& b)
{
    b.mov_imm32(11, kStatusOff);
    b.add_reg(true, 11, 19, 11);
    b.ldr_uoff(false, 10, 11, 0);
    b.movz(12, 1, 0, false);
    b.and_reg(false, 10, 10, 12);
    const size_t not_running = b.cbz_placeholder(false, 10, false);
    b.mov_imm32(12, 1);
    b.subs_reg(true, 24, 24, 12);
    const size_t exhausted = b.cbz_placeholder(true, 24, false);
    b.ldr_uoff(false, 10, 25, (uint32_t)offsetof(SpuChainTable, base_ls));
    b.ldr_uoff(false, 11, 25, (uint32_t)offsetof(SpuChainTable, size));
    b.sub_reg(false, 12, 9, 10);
    b.subs_reg(false, 31, 12, 11);
    b.cset(false, 13, 2);                   /* off >= size */
    const size_t bad_range = b.cbz_placeholder(false, 13, true);
    b.mov_imm32(14, 3);
    b.and_reg(false, 14, 12, 14);
    const size_t bad_align = b.cbz_placeholder(false, 14, true);
    b.ldr_uoff(true, 11, 25, (uint32_t)offsetof(SpuChainTable, fns));
    b.lsr_imm(false, 12, 12, 2);
    b.lsl_imm(true, 12, 12, 3);
    b.add_reg(true, 11, 11, 12);
    b.ldar_x(11, 11);
    const size_t missing = b.cbz_placeholder(true, 11, false);
    b.br_reg(11);
    const size_t fallback = b.pos();
    b.patch_cbz(not_running, fallback);
    b.patch_cbz(exhausted, fallback);
    b.patch_cbz(bad_range, fallback);
    b.patch_cbz(bad_align, fallback);
    b.patch_cbz(missing, fallback);
    b.mov_imm32(0, JIT_CONTINUE);
    emit_epilogue(b);
}

static void emit_exit_continue_imm(A64Builder& b, uint32_t next_pc)
{
    b.mov_imm32(9, next_pc);
    b.str_uoff(false, 9, 23, 0);
    if (spu_chain_enabled()) emit_chain_lookup(b);
    else {
        b.mov_imm32(0, JIT_CONTINUE);
        emit_epilogue(b);
    }
}

static void emit_exit_continue_reg(A64Builder& b, int wreg)
{
    b.str_uoff(false, wreg, 23, 0);
    if (spu_chain_enabled()) {
        if (wreg != 9) b.mov_wreg(9, wreg);
        emit_chain_lookup(b);
    } else {
        b.mov_imm32(0, JIT_CONTINUE);
        emit_epilogue(b);
    }
}

static size_t emit_cond_branch_test(A64Builder& b, const Decoded& d)
{
    const bool half = (d.op == SPU_brhz || d.op == SPU_brhnz);
    if (half) b.ldrh_uoff(9, 20, d.rt * 16u);
    else      b.ldr_uoff(false, 9, 20, d.rt * 16u);
    const bool nonzero_is_not_taken = (d.op == SPU_brz || d.op == SPU_brhz);
    return b.cbz_placeholder(false, 9, nonzero_is_not_taken);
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

/* Local backward branches are compiled inside one JIT block; the x24
 * budget returns to the dispatcher periodically for status/job-return
 * checks, just as the PPU JIT's x23 budget does. */
struct SpuLoopLabels {
    uint32_t pc[64];
    size_t pos[64];
    int n = 0;
    void add(uint32_t p, size_t o)
    {
        if (n < 64) { pc[n] = p; pos[n] = o; n++; }
    }
    bool find(uint32_t p, size_t* out) const
    {
        for (int i = n - 1; i >= 0; --i) {
            if (pc[i] == p) { *out = pos[i]; return true; }
        }
        return false;
    }
};

static void emit_local_loop_branch(A64Builder& b, uint32_t target, size_t target_pos)
{
    b.mov_imm32(10, 1);
    b.subs_reg(true, 24, 24, 10);
    const size_t exhausted = b.cbz_placeholder(true, 24, false);
    emit_add_const(b, 11, 19, kStatusOff);
    b.ldr_uoff(false, 10, 11, 0);
    b.movz(11, 1, 0, false);
    b.and_reg(false, 10, 10, 11);
    const size_t not_running = b.cbz_placeholder(false, 10, false);
    const size_t loop = b.b_placeholder();
    b.patch_cbz(exhausted, b.pos());
    b.patch_cbz(not_running, b.pos());
    emit_exit_continue_nolink(b, target);
    b.patch_b(loop, target_pos);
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

static bool emit_instruction(A64Builder& b, const Decoded& d, uint32_t pc, uint32_t next,
                              const SpuLoopLabels* labels)
{
    if (emit_inline_common(b, d)) return false;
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

    case SPU_br: case SPU_bra: {
        size_t target_pos;
        if (labels && d.tgt < pc && labels->find(d.tgt, &target_pos)) {
            emit_local_loop_branch(b, d.tgt, target_pos);
            return true;
        }
        emit_exit_continue_imm(b, d.tgt);
        return true;
    }
    case SPU_brsl: case SPU_brasl: {
        emit_store_link(b, d.rt, next);
        size_t target_pos;
        if (labels && d.tgt < pc && labels->find(d.tgt, &target_pos)) {
            emit_local_loop_branch(b, d.tgt, target_pos);
            return true;
        }
        emit_exit_continue_imm(b, d.tgt);
        return true;
    }
    case SPU_brz: case SPU_brnz: case SPU_brhz: case SPU_brhnz: {
        /* For brz/brhz, a nonzero condition means not taken; for brnz/brhnz,
         * a zero condition means not taken. Jump over the taken exit. */
        const size_t to_next = emit_cond_branch_test(b, d);
        size_t target_pos;
        if (labels && d.tgt < pc && labels->find(d.tgt, &target_pos)) {
            emit_local_loop_branch(b, d.tgt, target_pos);
            b.patch_cbz(to_next, b.pos());
            return false;
        }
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
        b.ldr_uoff(false, 9, 20, d.ra * 16u);
        if (d.op == SPU_heqi || d.op == SPU_hgti || d.op == SPU_hlgti)
            b.mov_imm32(10, (uint32_t)d.imm);
        else
            b.ldr_uoff(false, 10, 20, d.rb * 16u);
        b.subs_reg(false, 31, 9, 10);
        const int cond = (d.op == SPU_heq || d.op == SPU_heqi) ? 0 :
                         (d.op == SPU_hlgt || d.op == SPU_hlgti) ? 8 : 12;
        b.cset(false, 0, cond);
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
    std::unique_ptr<std::atomic<uintptr_t>[]> chain_fns;
    SpuChainTable chain{};
    uint32_t nwords = 0;
    std::atomic<uint64_t> entries{0};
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

static int spu_blockprof_interval_s()
{
    static int sec = -1;
    if (sec < 0) {
        const char* e = getenv("SPU_JOBPROF");
        sec = e ? atoi(e) : 0;
        if (sec < 0) sec = 0;
    }
    return sec;
}

static void spu_blockprof_poll()
{
    const int sec = spu_blockprof_interval_s();
    if (!sec) return;
    static thread_local uint32_t tick;
    if ((++tick & 255u) != 0) return;
    using namespace std::chrono;
    const int64_t now = duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
    static std::atomic<int64_t> next_ns{0};
    int64_t next = next_ns.load(std::memory_order_relaxed);
    if (next == 0) {
        next_ns.compare_exchange_strong(next, now + (int64_t)sec * 1000000000LL,
                                        std::memory_order_relaxed);
        return;
    }
    if (now < next) return;
    if (!next_ns.compare_exchange_strong(next, now + (int64_t)sec * 1000000000LL,
                                         std::memory_order_relaxed))
        return;
    std::lock_guard<std::mutex> lock(g_cache_lock);
    uint64_t total = 0;
    for (auto& kv : g_images) {
        const uint64_t n = kv.second->entries.exchange(0, std::memory_order_relaxed);
        if (!n) continue;
        total += n;
        fprintf(stderr, "[spu-blockprof] fp=0x%016llX size=%u n=%llu\n",
                (unsigned long long)kv.first.fp, kv.second->size, (unsigned long long)n);
    }
    if (total)
        fprintf(stderr, "[spu-blockprof] %.1fs total=%llu\n", (double)sec,
                (unsigned long long)total);
    fflush(stderr);
}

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
    img->chain_fns = std::make_unique<std::atomic<uintptr_t>[]>(img->nwords);
    for (uint32_t i = 0; i < img->nwords; i++)
        img->chain_fns[i].store(0, std::memory_order_relaxed);
    img->chain.base_ls = img->base_ls;
    img->chain.size = img->size;
    img->chain.fns = img->chain_fns.get();
    for (int i = 0; i < 4; i++)
        img->chain.ctl[i] = &s_ctl_tables[i][0][0];
    img->chain.rotq_idx = &s_rotq_idx[0][0];
    img->chain.shlq_idx = &s_shlq_idx[0][0];
    memcpy(img->chain.iota, kSpuIota, sizeof(img->chain.iota));
    memcpy(img->chain.shufb_lut, kShufbLut, sizeof(img->chain.shufb_lut));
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
                          SpuJitFn& fn_out, SpuJitFn& chain_out, uint16_t& count_out)
{
    A64Builder b;
    emit_prologue(b);
    const size_t chain_body_pos = b.pos();
    uint32_t pc = start_pc;
    uint32_t count = 0;
    bool ended = false;
    SpuLoopLabels labels;
    while (count < kMaxBlockInsns) {
        uint32_t raw = 0;
        if (!fetch_word(img, pc, &raw)) {
            if (!count) return false;
            emit_exit_continue_nolink(b, pc);
            ended = true;
            break;
        }
        Decoded d;
        decode_insn(raw, pc, &d);
        if (!op_supported(d)) {
            if (!count) return false;
            emit_exit_continue_nolink(b, pc);
            ended = true;
            break;
        }
        const uint32_t next = (pc + 4u) & 0x3FFFCu;
        labels.add(pc, b.pos());
        if (count + 1 < kMaxBlockInsns &&
            (d.op == SPU_brz || d.op == SPU_brnz || d.op == SPU_brhz || d.op == SPU_brhnz)) {
            size_t local_pos = 0;
            const bool taken_local = d.tgt < pc && labels.find(d.tgt, &local_pos);
            uint32_t raw2 = 0;
            if (!taken_local && fetch_word(img, next, &raw2)) {
                Decoded d2;
                decode_insn(raw2, next, &d2);
                size_t loop_pos = 0;
                if ((d2.op == SPU_br || d2.op == SPU_bra) &&
                    d2.tgt < next && labels.find(d2.tgt, &loop_pos)) {
                    const size_t to_next = emit_cond_branch_test(b, d);
                    emit_exit_continue_imm(b, d.tgt);
                    b.patch_cbz(to_next, b.pos());
                    emit_local_loop_branch(b, d2.tgt, loop_pos);
                    count += 2;
                    ended = true;
                    break;
                }
            }
        }
        const bool stop = emit_instruction(b, d, pc, next, &labels);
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
    fn_out = (SpuJitFn)rx;
    chain_out = (SpuJitFn)((uint8_t*)rx + chain_body_pos * sizeof(uint32_t));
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

static SpuJitFn get_block_fn(SpuImage& img, uint32_t pc)
{
    SpuBlock* blk = lookup_block(img, pc);
    if (!blk) return nullptr;
    const uint8_t st0 = blk->state.load(std::memory_order_acquire);
    if (st0 == 1) return (SpuJitFn)blk->fn.load(std::memory_order_relaxed);
    if (st0 == 2) return nullptr;
    std::lock_guard<std::mutex> lock(g_cache_lock);
    const uint8_t st = blk->state.load(std::memory_order_relaxed);
    if (st == 1) return (SpuJitFn)blk->fn.load(std::memory_order_relaxed);
    if (st == 2) return nullptr;
    SpuJitFn fn = nullptr;
    SpuJitFn chain = nullptr;
    uint16_t count = 0;
    if (compile_block(img, pc, fn, chain, count)) {
        const uint32_t idx = (pc - img.base_ls) >> 2;
        img.chain.fns[idx].store((uintptr_t)chain, std::memory_order_release);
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
        SpuJitFn fn = nullptr;
        if (pc >= img->base_ls && pc - img->base_ls + 4u <= img->size)
            fn = get_block_fn(*img, pc);
        if (!fn) {
            if (spu_interp_step_once(ctx)) return 1;
            continue;
        }
        const bool bp = spu_blockprof_interval_s() > 0;
        if (bp) img->entries.fetch_add(1, std::memory_order_relaxed);
        const uint32_t r = fn(ctx, &img->chain);
        if (bp) spu_blockprof_poll();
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
