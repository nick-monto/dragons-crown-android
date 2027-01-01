#include "ppu_runtime.h"

#include "guest_image.h"
#include "ppu_interp.h"
#include "ppu_jit.h"
#include "jit_code_mem.h"

#include "ppu_recomp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unordered_map>
#include <unordered_set>
#include <mutex>
#include <atomic>
#include <algorithm>
#include <vector>

struct JitEntry {
    PpuJitBlock block;
    uint32_t pc = 0;
    bool failed = false;
    PpuJitChainEntry chain{};
};

extern "C" {
const PpuJitChainEntry* g_ppu_jit_chain[PPU_JIT_FAST_SLOTS];
extern unsigned char g_ppu_vm_page[65536];
extern const unsigned char* g_spu_coh_bits;
}

extern "C" {
void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
void (*ppu_lookup_registered(uint32_t addr))(ppu_context*);
int  ppu_opd_resolve(uint32_t opd, uint32_t* code, uint32_t* toc);
void ps3_hle_call(uint32_t nid, ppu_context* ctx);
void lv2_syscall(ppu_context* ctx);
int ppu_stwcx32_ctx(ppu_context* self, uint64_t ea, uint32_t expected, uint32_t val);
int ppu_stdcx64_ctx(ppu_context* self, uint64_t ea, uint64_t expected, uint64_t val);

/* There is no static PPU lift any more; the toolkit scaffold's diagnostics
 * still iterate function_table, so keep the symbol present and empty. */
const func_entry function_table[] = { { 0, nullptr, nullptr } };
const uint64_t function_table_count = 0;
}

namespace {
constexpr uint64_t kResvInvalid = 0x100000000ull;
}

/* Lightweight, run-wide counters used to find what the guest actually spends
 * its PPU time on. Enabled by DCP3_PPU_PROF=1; off otherwise. */
static int s_prof_on = -1;
static uint64_t s_prof_blocks, s_prof_mem_r, s_prof_mem_w, s_prof_fallback;
static uint64_t s_prof_fb_ops[PPU_OP_VMX + 1];
static uint64_t s_prof_slow_ops[PPU_OP_VMX + 1];
/* VMX slow-op breakdown for DCP3_PPU_PROF=1:
 * [0..1023]   opcode 31 X-form XO
 * [1024..1087] opcode 4 VA-form XO
 * [1088..2111] opcode 4 other X-form XO */
static uint64_t s_prof_vmx_slow[2112];
/* Byte-shift store slow calls, split by EA alignment:
 * 0 stvlx, 1 stvrx, 2 stvlxl, 3 stvrxl; [0]=aligned, [1]=unaligned. */
static uint64_t s_prof_vmx_bs_split[4][2];

/* Hot JIT block starts, 4-way associative by guest PC. Only touched when
 * DCP3_PPU_PROF is on. */
struct PpuFuncRange { uint32_t start, end; };
static std::vector<PpuFuncRange> s_prof_funcs;
constexpr size_t kHotSlots = 1u << 15;
constexpr int kHotWays = 4;
static uint32_t s_hot_pc[kHotSlots];
static uint64_t s_hot_hits[kHotSlots];
static void ppu_prof_hot(uint32_t pc)
{
    const size_t base = ((size_t)(pc >> 2) * 2654435761u) & (kHotSlots - 1);
    for (int w = 0; w < kHotWays; w++) {
        const size_t idx = (base + (size_t)w) & (kHotSlots - 1);
        if (__atomic_load_n(&s_hot_pc[idx], __ATOMIC_RELAXED) == pc) {
            __atomic_fetch_add(&s_hot_hits[idx], 1, __ATOMIC_RELAXED);
            return;
        }
    }
    for (int w = 0; w < kHotWays; w++) {
        const size_t idx = (base + (size_t)w) & (kHotSlots - 1);
        uint32_t zero = 0;
        if (__atomic_compare_exchange_n(&s_hot_pc[idx], &zero, pc, false,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            __atomic_store_n(&s_hot_hits[idx], 1, __ATOMIC_RELAXED);
            return;
        }
    }
}
static uint32_t ppu_prof_func_for(uint32_t pc)
{
    size_t lo = 0, hi = s_prof_funcs.size();
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (s_prof_funcs[mid].start <= pc) lo = mid + 1;
        else hi = mid;
    }
    if (!lo) return 0;
    const PpuFuncRange& r = s_prof_funcs[lo - 1];
    return pc >= r.start && pc <= r.end ? r.start : 0;
}
static bool ppu_prof_on(void)
{
    if (s_prof_on < 0) {
        const char* e = getenv("DCP3_PPU_PROF");
        s_prof_on = (e && e[0] && strcmp(e, "0") != 0) ? 1 : 0;
    }
    return s_prof_on != 0;
}
static inline void ppu_prof_inc(uint64_t* p)
{
    if (ppu_prof_on()) __atomic_fetch_add(p, 1, __ATOMIC_RELAXED);
}
extern "C" void dcps3_ppu_prof_slow(uint16_t op, int is_fp)
{
    (void)is_fp;
    if (op > PPU_OP_VMX) op = PPU_OP_VMX;
    ppu_prof_inc(&s_prof_slow_ops[op]);
}
extern "C" void dcps3_ppu_prof_vmx_slow(uint32_t raw, uint32_t ea)
{
    if (!ppu_prof_on()) return;
    const uint32_t opcd = raw >> 26;
    uint32_t key;
    if (opcd == 31u) {
        const uint32_t xo = (raw >> 1) & 0x3ffu;
        key = xo;
        int bi = -1;
        switch (xo) {
        case 647: bi = 0; break; /* stvlx */
        case 679: bi = 1; break; /* stvrx */
        case 903: bi = 2; break; /* stvlxl */
        case 935: bi = 3; break; /* stvrxl */
        default: break;
        }
        if (bi >= 0) {
            const int unaligned = (ea & 15u) != 0;
            __atomic_fetch_add(&s_prof_vmx_bs_split[bi][unaligned], 1, __ATOMIC_RELAXED);
        }
    } else if (opcd == 4u) {
        const uint32_t low6 = raw & 0x3fu;
        /* VA-form XO lives in bits 26..31; other VMX forms use the low 11
         * bits and are keyed separately so they cannot collide. */
        key = (low6 >= 32u && low6 <= 47u) ? 1024u + low6
                                           : 1088u + (raw & 0x7ffu);
    } else {
        return;
    }
    __atomic_fetch_add(&s_prof_vmx_slow[key], 1, __ATOMIC_RELAXED);
}
static const char* vmx_slow_name(uint32_t key, char* buf, size_t n)
{
    if (key < 1024u) {
        switch (key) {
        case 6: return "lvsl"; case 7: return "lvebx";
        case 38: return "lvsr"; case 39: return "lvehx";
        case 71: return "lvewx"; case 103: return "lvx";
        case 135: return "stvebx"; case 167: return "stvehx";
        case 199: return "stvewx"; case 231: return "stvx";
        case 359: return "lvxl"; case 487: return "stvxl";
        case 519: return "lvlx"; case 551: return "lvrx";
        case 647: return "stvlx"; case 679: return "stvrx";
        case 775: return "lvlxl"; case 807: return "lvrxl";
        case 903: return "stvlxl"; case 935: return "stvrxl";
        default: break;
        }
        snprintf(buf, n, "xo_%03X", (unsigned)key);
        return buf;
    }
    if (key < 1088u) {
        switch (key - 1024u) {
        case 32: return "vmhaddshs"; case 33: return "vmhraddshs";
        case 34: return "vmladduhm"; case 36: return "vmsumubm";
        case 37: return "vmsummbm"; case 38: return "vmsumuhm";
        case 39: return "vmsumuhs"; case 40: return "vmsumshm";
        case 41: return "vmsumshs"; case 42: return "vsel";
        case 43: return "vperm"; case 44: return "vsldoi";
        case 46: return "vmaddfp"; case 47: return "vnmsubfp";
        default: break;
        }
        snprintf(buf, n, "va_%02X", (unsigned)(key - 1024u));
        return buf;
    }
    snprintf(buf, n, "x_%03X", (unsigned)(key - 1088u));
    return buf;
}

/* PPU_MEMW_STATS=1: classify JIT slow stores that reach dcps3_jit_mem_write.
 * The page byte is the same g_ppu_vm_page table the JIT tests before taking
 * its inline store path, so this separates missing page permissions from
 * stores that intentionally bypassed the inline path (VMX/etc). */
static int s_memw_on = -1;
static uint64_t s_memw_w[5];
static uint64_t s_memw_r[5];
static uint64_t s_memw_line[2];
static uint32_t s_memw_page[65536];
static int memw_stats_on(void)
{
    if (s_memw_on < 0) {
        const char* e = getenv("PPU_MEMW_STATS");
        s_memw_on = (e && e[0] && strcmp(e, "0") != 0) ? 1 : 0;
    }
    return s_memw_on != 0;
}
static inline void memw_record(uint32_t ea, uint32_t width)
{
    if (!memw_stats_on()) return;
    const int wi = width == 1 ? 0 : width == 2 ? 1 : width == 4 ? 2 : width == 8 ? 3 : 4;
    __atomic_fetch_add(&s_memw_w[wi], 1, __ATOMIC_RELAXED);
    const uint32_t page = (ea >> 16) & 0xFFFFu;
    const unsigned char pg = g_ppu_vm_page[page];
    const int ri = (pg & 8u) ? 0 : (pg & 4u) ? 1 : (pg & 2u) ? 2 : !pg ? 3 : 4;
    __atomic_fetch_add(&s_memw_r[ri], 1, __ATOMIC_RELAXED);
    const unsigned char* bits = g_spu_coh_bits;
    const int lr = (bits && ((bits[(ea >> 10)] >> ((ea >> 7) & 7)) & 1u)) ? 1 : 0;
    __atomic_fetch_add(&s_memw_line[lr], 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_memw_page[page], 1, __ATOMIC_RELAXED);
}
static void memw_report(double window_s)
{
    if (!memw_stats_on()) return;
    uint64_t w[5] = {}, r[5] = {}, total = 0;
    for (int i = 0; i < 5; i++) {
        w[i] = __atomic_exchange_n(&s_memw_w[i], 0, __ATOMIC_RELAXED);
        r[i] = __atomic_exchange_n(&s_memw_r[i], 0, __ATOMIC_RELAXED);
        total += w[i];
    }
    const uint64_t lres = __atomic_exchange_n(&s_memw_line[1], 0, __ATOMIC_RELAXED);
    const uint64_t lfree = __atomic_exchange_n(&s_memw_line[0], 0, __ATOMIC_RELAXED);
    struct Top { uint32_t n; uint32_t page; };
    Top top[8] = {};
    for (uint32_t p = 0; p < 65536; p++) {
        const uint32_t n = __atomic_exchange_n(&s_memw_page[p], 0, __ATOMIC_RELAXED);
        if (!n) continue;
        for (int k = 0; k < 8; k++) {
            if (n > top[k].n) {
                for (int j = 7; j > k; j--) top[j] = top[j - 1];
                top[k] = { n, p };
                break;
            }
        }
    }
    if (!total) return;
    fprintf(stderr,
            "[ppu-memw] %.1fs total=%llu w1=%llu w2=%llu w4=%llu w8=%llu w?=%llu "
            "st=%llu coh=%llu wr=%llu zero=%llu other=%llu lres=%llu lfree=%llu",
            window_s, (unsigned long long)total,
            (unsigned long long)w[0], (unsigned long long)w[1],
            (unsigned long long)w[2], (unsigned long long)w[3],
            (unsigned long long)w[4], (unsigned long long)r[0],
            (unsigned long long)r[1], (unsigned long long)r[2],
            (unsigned long long)r[3], (unsigned long long)r[4],
            (unsigned long long)lres, (unsigned long long)lfree);
    for (int k = 0; k < 8 && top[k].n; k++)
        fprintf(stderr, " top:0x%08X=%u",
                (unsigned)(top[k].page << 16), top[k].n);
    fprintf(stderr, "\n");
    fflush(stderr);
}

extern "C" void dcps3_ppu_prof_report(double window_s)
{
    memw_report(window_s);
    if (!ppu_prof_on()) return;
    const uint64_t blocks = __atomic_exchange_n(&s_prof_blocks, 0, __ATOMIC_RELAXED);
    const uint64_t mr = __atomic_exchange_n(&s_prof_mem_r, 0, __ATOMIC_RELAXED);
    const uint64_t mw = __atomic_exchange_n(&s_prof_mem_w, 0, __ATOMIC_RELAXED);
    const uint64_t fb = __atomic_exchange_n(&s_prof_fallback, 0, __ATOMIC_RELAXED);
    uint64_t fb_top[6] = {0}, slow_top[6] = {0};
    uint16_t fb_op[6] = {0}, slow_op[6] = {0};
    for (int i = 1; i <= PPU_OP_VMX; i++) {
        const uint64_t f = __atomic_exchange_n(&s_prof_fb_ops[i], 0, __ATOMIC_RELAXED);
        const uint64_t s = __atomic_exchange_n(&s_prof_slow_ops[i], 0, __ATOMIC_RELAXED);
        for (int k = 0; k < 6; k++) {
            if (f > fb_top[k]) {
                for (int j = 5; j > k; j--) { fb_top[j] = fb_top[j-1]; fb_op[j] = fb_op[j-1]; }
                fb_top[k] = f; fb_op[k] = (uint16_t)i; break;
            }
        }
        for (int k = 0; k < 6; k++) {
            if (s > slow_top[k]) {
                for (int j = 5; j > k; j--) { slow_top[j] = slow_top[j-1]; slow_op[j] = slow_op[j-1]; }
                slow_top[k] = s; slow_op[k] = (uint16_t)i; break;
            }
        }
    }
    fprintf(stderr, "[ppu-prof] %.1fs blocks=%llu mem_r=%llu mem_w=%llu fallback=%llu",
            window_s, (unsigned long long)blocks, (unsigned long long)mr,
            (unsigned long long)mw, (unsigned long long)fb);
    for (int k = 0; k < 6 && fb_top[k]; k++)
        fprintf(stderr, " fb:%s=%llu", ppu_op_name((PpuOp)fb_op[k]),
                (unsigned long long)fb_top[k]);
    for (int k = 0; k < 6 && slow_top[k]; k++)
        fprintf(stderr, " slow:%s=%llu", ppu_op_name((PpuOp)slow_op[k]),
                (unsigned long long)slow_top[k]);
    fprintf(stderr, "\n");
    uint64_t vmx_top[6] = {0};
    uint32_t vmx_key[6] = {0};
    for (uint32_t i = 0; i < 2112u; i++) {
        const uint64_t v = __atomic_exchange_n(&s_prof_vmx_slow[i], 0, __ATOMIC_RELAXED);
        if (!v) continue;
        for (int k = 0; k < 6; k++) {
            if (v > vmx_top[k]) {
                for (int j = 5; j > k; j--) { vmx_top[j] = vmx_top[j-1]; vmx_key[j] = vmx_key[j-1]; }
                vmx_top[k] = v; vmx_key[k] = i; break;
            }
        }
    }
    uint64_t bs[4][2] = {};
    int bs_any = 0;
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 2; j++) {
            bs[i][j] = __atomic_exchange_n(&s_prof_vmx_bs_split[i][j], 0, __ATOMIC_RELAXED);
            bs_any |= bs[i][j] != 0;
        }
    }
    if (vmx_top[0]) {
        fprintf(stderr, "[ppu-vmxsl] %.1fs", window_s);
        char nb[32];
        for (int k = 0; k < 6 && vmx_top[k]; k++)
            fprintf(stderr, " %s=%llu", vmx_slow_name(vmx_key[k], nb, sizeof nb),
                    (unsigned long long)vmx_top[k]);
        if (bs_any)
            fprintf(stderr, " | stvlx:a=%llu/u=%llu stvrx:a=%llu/u=%llu stvlxl:a=%llu/u=%llu stvrxl:a=%llu/u=%llu",
                    (unsigned long long)bs[0][0], (unsigned long long)bs[0][1],
                    (unsigned long long)bs[1][0], (unsigned long long)bs[1][1],
                    (unsigned long long)bs[2][0], (unsigned long long)bs[2][1],
                    (unsigned long long)bs[3][0], (unsigned long long)bs[3][1]);
        fprintf(stderr, "\n");
    } else if (bs_any) {
        fprintf(stderr, "[ppu-vmxsl] %.1fs stvlx:a=%llu/u=%llu stvrx:a=%llu/u=%llu stvlxl:a=%llu/u=%llu stvrxl:a=%llu/u=%llu\n",
                window_s,
                (unsigned long long)bs[0][0], (unsigned long long)bs[0][1],
                (unsigned long long)bs[1][0], (unsigned long long)bs[1][1],
                (unsigned long long)bs[2][0], (unsigned long long)bs[2][1],
                (unsigned long long)bs[3][0], (unsigned long long)bs[3][1]);
    }
    struct Hot { uint64_t hits; uint32_t pc; };
    Hot hot[8] = {};
    for (size_t i = 0; i < kHotSlots; i++) {
        const uint64_t h = __atomic_exchange_n(&s_hot_hits[i], 0, __ATOMIC_RELAXED);
        if (!h) continue;
        const uint32_t pc = s_hot_pc[i];
        for (int k = 0; k < 8; k++) {
            if (h > hot[k].hits) {
                for (int j = 7; j > k; j--) hot[j] = hot[j - 1];
                hot[k] = { h, pc };
                break;
            }
        }
    }
    if (hot[0].hits) {
        fprintf(stderr, "[ppu-hot] %.1fs", window_s);
        for (int k = 0; k < 8 && hot[k].hits; k++) {
            const uint32_t fn = ppu_prof_func_for(hot[k].pc);
            fprintf(stderr, " func_%08X+0x%X=%llu", fn ? fn : hot[k].pc,
                    fn ? hot[k].pc - fn : 0u, (unsigned long long)hot[k].hits);
        }
        fprintf(stderr, "\n");
    }
    fflush(stderr);
}

/* The port's interpreter/JIT use PpuState rather than toolkit ppu_context
 * during execution. Keep the context's reservation slot live so the
 * toolkit's cross-thread reservation breaks and SPU coherence apply, and
 * route store-conditionals through its atomic implementation. */
extern "C" void dcps3_ppu_reservation_open(PpuState* st, uint32_t ea, uint64_t value)
{
    if (!st) return;
    st->reserve_addr = ea;
    st->reserve_value = value;
    st->reserve_valid = 1;
    if (ppu_context* c = (ppu_context*)st->owner) {
        __atomic_store_n(&c->reserve_value, value, __ATOMIC_RELAXED);
        __atomic_store_n(&c->reserve_valid, 1, __ATOMIC_RELAXED);
        __atomic_store_n(&c->reserve_addr, (uint64_t)ea, __ATOMIC_RELEASE);
    }
}

extern "C" int dcps3_ppu_store_conditional32(PpuState* st, uint32_t ea,
                                             uint32_t expected, uint32_t val)
{
    ppu_context* c = st ? (ppu_context*)st->owner : nullptr;
    if (c) {
        int ok = 0;
        if (st->reserve_valid && st->reserve_addr == ea &&
            __atomic_load_n(&c->reserve_addr, __ATOMIC_RELAXED) == (uint64_t)ea) {
            ok = ppu_stwcx32_ctx(c, ea, expected, val);
        }
        __atomic_store_n(&c->reserve_addr, kResvInvalid, __ATOMIC_RELAXED);
        __atomic_store_n(&c->reserve_valid, 0, __ATOMIC_RELAXED);
        return ok;
    }
    if (vm_base) {
        uint32_t exp = __builtin_bswap32(expected);
        const uint32_t nv = __builtin_bswap32(val);
        return __atomic_compare_exchange_n((uint32_t*)(vm_base + ea), &exp, nv,
                                           0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST) ? 1 : 0;
    }
    return 0;
}

extern "C" int dcps3_ppu_store_conditional64(PpuState* st, uint32_t ea,
                                             uint64_t expected, uint64_t val)
{
    ppu_context* c = st ? (ppu_context*)st->owner : nullptr;
    if (c) {
        int ok = 0;
        if (st->reserve_valid && st->reserve_addr == ea &&
            __atomic_load_n(&c->reserve_addr, __ATOMIC_RELAXED) == (uint64_t)ea) {
            ok = ppu_stdcx64_ctx(c, ea, expected, val);
        }
        __atomic_store_n(&c->reserve_addr, kResvInvalid, __ATOMIC_RELAXED);
        __atomic_store_n(&c->reserve_valid, 0, __ATOMIC_RELAXED);
        return ok;
    }
    if (vm_base) {
        uint64_t exp = __builtin_bswap64(expected);
        const uint64_t nv = __builtin_bswap64(val);
        return __atomic_compare_exchange_n((uint64_t*)(vm_base + ea), &exp, nv,
                                           0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST) ? 1 : 0;
    }
    return 0;
}


extern "C" uint64_t dcps3_jit_mem_read(uint32_t ea, uint32_t width, uint32_t sign_ext)
{
    ppu_prof_inc(&s_prof_mem_r);
    uint64_t v = 0;
    switch (width) {
    case 1: v = vm_read8(ea); if (sign_ext) v = (uint64_t)(int64_t)(int8_t)v; break;
    case 2: v = vm_read16(ea); if (sign_ext) v = (uint64_t)(int64_t)(int16_t)v; break;
    case 4: v = vm_read32(ea); if (sign_ext) v = (uint64_t)(int64_t)(int32_t)v; break;
    case 8: v = vm_read64(ea); break;
    default: break;
    }
    return v;
}

extern "C" void dcps3_jit_mem_write(uint32_t ea, uint32_t width, uint64_t value)
{
    ppu_prof_inc(&s_prof_mem_w);
    memw_record(ea, width);
    switch (width) {
    case 1: vm_write8(ea, (uint8_t)value); break;
    case 2: vm_write16(ea, (uint16_t)value); break;
    case 4: vm_write32(ea, (uint32_t)value); break;
    case 8: vm_write64(ea, value); break;
    default: break;
    }
}

namespace {

std::unordered_set<uint32_t> s_code_set;
std::unordered_map<uint32_t, uint32_t> s_imports;
uint32_t s_import_lo = 0xFFFFFFFFu, s_import_hi = 0;
std::unordered_map<uint32_t, JitEntry> s_jit_cache;
std::mutex s_jit_lock;
/* Direct-mapped lock-free cache of the last JIT entry for a PC. Entries in
 * s_jit_cache are node-stable, so a published pointer stays valid for the
 * process lifetime. Each hit avoids the mutex and hash lookup on every
 * guest basic-block transition. */
constexpr size_t kJitFastSlots = PPU_JIT_FAST_SLOTS;
static const JitEntry* s_jit_fast[kJitFastSlots];
static inline size_t jit_fast_slot(uint32_t pc)
{
    return (size_t)ppu_jit_chain_slot(pc);
}
std::atomic<bool> s_jit_fetch_warned{false};
uint32_t s_main_code = 0;
int s_installed = 0;

bool jit_fetch(void*, uint32_t pc, uint32_t* out)
{
    *out = vm_read32(pc);
    return true;
}

void state_from_ctx(const ppu_context* ctx, PpuState* st)
{
    for (int i = 0; i < 32; i++) {
        st->gpr[i] = ctx->gpr[i];
        st->fpr[i] = ctx->fpr[i];
    }
    memcpy(st->vr, ctx->vr, sizeof st->vr);
    st->cr = ctx->cr;
    st->lr = ctx->lr;
    st->ctr = ctx->ctr;
    st->xer = ctx->xer;
    st->fpscr = ctx->fpscr;
    st->vscr = ctx->vscr;
    st->vrsave = ctx->vrsave;
    st->reserve_addr = ctx->reserve_addr;
    st->reserve_value = ctx->reserve_value;
    st->reserve_valid = (ctx->reserve_valid != 0 && ctx->reserve_addr < kResvInvalid) ? 1u : 0u;
    st->owner = (void*)ctx;
}

/* ctx->cia is deliberately not written back: on a worker thread it holds the
 * entry OPD that sys_ppu_thread.c re-resolves after an interrupt pass. */
void state_to_ctx(const PpuState* st, ppu_context* ctx)
{
    for (int i = 0; i < 32; i++) {
        ctx->gpr[i] = st->gpr[i];
        ctx->fpr[i] = st->fpr[i];
    }
    memcpy(ctx->vr, st->vr, sizeof st->vr);
    ctx->cr = st->cr;
    ctx->lr = st->lr;
    ctx->ctr = st->ctr;
    ctx->xer = st->xer;
    ctx->fpscr = st->fpscr;
    ctx->vscr = st->vscr;
    ctx->vrsave = st->vrsave;
    if (st->reserve_valid &&
        __atomic_load_n(&ctx->reserve_addr, __ATOMIC_ACQUIRE) == st->reserve_addr) {
        ctx->reserve_value = st->reserve_value;
        __atomic_store_n(&ctx->reserve_valid, 1, __ATOMIC_RELAXED);
        __atomic_store_n(&ctx->reserve_addr, st->reserve_addr, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&ctx->reserve_valid, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&ctx->reserve_addr, kResvInvalid, __ATOMIC_RELAXED);
    }
}

bool mem_read(void*, uint32_t ea, void* out, size_t n)
{
    uint8_t* d = (uint8_t*)out;
    if (!d) return false;
    if (n == 0) return true;
    if (ea > 0xFFFFFFFFu - (uint32_t)(n - 1)) return false;
    switch (n) {
    case 1:
        d[0] = vm_read8(ea);
        return true;
    case 2: {
        uint16_t v = vm_read16(ea);
        d[0] = (uint8_t)(v >> 8); d[1] = (uint8_t)v;
        return true;
    }
    case 4: {
        uint32_t v = vm_read32(ea);
        d[0] = (uint8_t)(v >> 24); d[1] = (uint8_t)(v >> 16);
        d[2] = (uint8_t)(v >> 8);  d[3] = (uint8_t)v;
        return true;
    }
    case 8: {
        uint64_t v = vm_read64(ea);
        d[0] = (uint8_t)(v >> 56); d[1] = (uint8_t)(v >> 48);
        d[2] = (uint8_t)(v >> 40); d[3] = (uint8_t)(v >> 32);
        d[4] = (uint8_t)(v >> 24); d[5] = (uint8_t)(v >> 16);
        d[6] = (uint8_t)(v >> 8);  d[7] = (uint8_t)v;
        return true;
    }
    default:
        for (size_t i = 0; i < n; i++) d[i] = vm_read8(ea + (uint32_t)i);
        return true;
    }
}

bool mem_write(void*, uint32_t ea, const void* in, size_t n)
{
    const uint8_t* d = (const uint8_t*)in;
    if (!d) return false;
    if (n == 0) return true;
    if (ea > 0xFFFFFFFFu - (uint32_t)(n - 1)) return false;
    switch (n) {
    case 1:
        vm_write8(ea, d[0]);
        return true;
    case 2:
        vm_write16(ea, (uint16_t)(((uint16_t)d[0] << 8) | d[1]));
        return true;
    case 4:
        vm_write32(ea, ((uint32_t)d[0] << 24) | ((uint32_t)d[1] << 16) |
                       ((uint32_t)d[2] << 8) | d[3]);
        return true;
    case 8:
        vm_write64(ea, ((uint64_t)d[0] << 56) | ((uint64_t)d[1] << 48) |
                       ((uint64_t)d[2] << 40) | ((uint64_t)d[3] << 32) |
                       ((uint64_t)d[4] << 24) | ((uint64_t)d[5] << 16) |
                       ((uint64_t)d[6] << 8) | d[7]);
        return true;
    default:
        for (size_t i = 0; i < n; i++) vm_write8(ea + (uint32_t)i, d[i]);
        return true;
    }
}

static void ppu_interp_entry(ppu_context* c);

/* Import stubs are guest code addresses. Intercept before fetching their
 * instructions: the real stub loads a libstub slot, while the lifted build
 * replaced it with ps3_hle_call(nid). Registered host functions (such as the
 * GCM FIFO callback sentinel) also stand in for guest code and must dispatch
 * before the interpreter fetches bytes there. */
bool interp_special(void* user, PpuState* st, uint32_t* pc)
{
    if (!s_imports.empty() && *pc >= s_import_lo && *pc <= s_import_hi) {
        auto it = s_imports.find(*pc);
        if (it != s_imports.end()) {
            ppu_context* ctx = (ppu_context*)user;
            const uint32_t ret = (uint32_t)st->lr;
            if (getenv("DCP3_INTERP_TRACE")) fprintf(stderr, "[ppu-interp] hle stub pc=0x%08X nid=0x%08X lr=0x%08X\n", *pc, it->second, ret);
            state_to_ctx(st, ctx);
            ps3_hle_call(it->second, ctx);
            state_from_ctx(ctx, st);
            st->lr = ret;      /* HLE is a callee; the stub returns through LR */
            *pc = ret;
            return true;
        }
    }
    void (*host_fn)(ppu_context*) = ppu_lookup_registered(*pc);
    if (host_fn && host_fn != ppu_interp_entry) {
        ppu_context* ctx = (ppu_context*)user;
        const uint32_t ret = (uint32_t)st->lr;
        state_to_ctx(st, ctx);
        host_fn(ctx);
        state_from_ctx(ctx, st);
        st->lr = ret;
        *pc = ret;
        return true;
    }
    return false;
}

static void ppu_interp_entry(ppu_context* c)
{
    dcps3_ppu_interp_shim(c);
}

void run_from_pc(ppu_context* ctx, uint32_t code)
{
    PpuState st;
    state_from_ctx(ctx, &st);
    PpuMemory mem;
    mem.user = nullptr;
    mem.read = mem_read;
    mem.write = mem_write;
    mem.special = interp_special;
    mem.special_user = ctx;

    uint32_t pc = code;
    const uint32_t return_lr = 0;
    uint64_t total_steps = 0;
    bool use_jit = !dcps3_ppu_interp_enabled() &&
                   dcps3_ppu_jit_enabled() && dcps3_ppu_jit_supported();
    if (use_jit && !dcps3_jit_code_available()) {
        fprintf(stderr, "[ppu-jit] memfd code memory unavailable; using interpreter\n");
        use_jit = false;
    }
    const bool prof_on = ppu_prof_on();

    for (;;) {
        if (use_jit) {
            /* Import stubs are intercepted before compiling the guest code. */
            if (!s_imports.empty() && pc >= s_import_lo && pc <= s_import_hi) {
                uint32_t p = pc;
                if (interp_special(ctx, &st, &p)) {
                    pc = p;
                    if (pc == return_lr) { state_to_ctx(&st, ctx); return; }
                    continue;
                }
            }
            PpuJitBlock block;
            bool failed = false;
            const size_t fslot = jit_fast_slot(pc);
            const JitEntry* fe = __atomic_load_n(&s_jit_fast[fslot], __ATOMIC_ACQUIRE);
            if (fe && fe->pc == pc) {
                block = fe->block;
                failed = fe->failed;
            } else {
                /* Registered host functions stand in for guest code at synthetic
                 * addresses (for example cellGcmSetupContext's FIFO callback
                 * sentinel); dispatch them instead of compiling the bytes there.
                 * Only checked on cache misses so hot guest blocks pay nothing. */
                void (*host_fn)(ppu_context*) = ppu_lookup_registered(pc);
                if (host_fn && host_fn != ppu_interp_entry) {
                    const uint32_t ret = (uint32_t)st.lr;
                    state_to_ctx(&st, ctx);
                    host_fn(ctx);
                    state_from_ctx(ctx, &st);
                    st.lr = ret;
                    pc = ret;
                    if (pc == return_lr) { state_to_ctx(&st, ctx); return; }
                    continue;
                }
                const JitEntry* ep = nullptr;
                {
                    std::lock_guard<std::mutex> lock(s_jit_lock);
                    auto it = s_jit_cache.find(pc);
                    if (it == s_jit_cache.end()) {
                        JitEntry e;
                        e.pc = pc;
                        char err[160];
                        if (dcps3_ppu_jit_compile_block(pc, jit_fetch, nullptr, &e.block, err, sizeof err)) {
                            if (getenv("DCP3_JIT_TRACE"))
                                fprintf(stderr, "[ppu-jit] compiled pc=0x%08X insns=%u bytes=%u\n",
                                        pc, e.block.insn_count, e.block.code_size);
                        } else {
                            e.failed = true;
                            bool expected = false;
                            if (s_jit_fetch_warned.compare_exchange_strong(expected, true))
                                fprintf(stderr, "[ppu-jit] compile failed at pc=0x%08X: %s\n", pc, err);
                        }
                        e.chain.chain_fn = (uint64_t)(uintptr_t)e.block.chain_fn;
                        e.chain.pc = pc;
                        e.chain.reserved = 0;
                        it = s_jit_cache.emplace(pc, e).first;
                    }
                    ep = &it->second;
                    block = ep->block;
                    failed = ep->failed;
                }
                __atomic_store_n(&s_jit_fast[fslot], ep, __ATOMIC_RELEASE);
                __atomic_store_n(&g_ppu_jit_chain[fslot], &ep->chain, __ATOMIC_RELEASE);
            }
            if (!failed && block.fn) {
                if (prof_on) { ppu_prof_inc(&s_prof_blocks); ppu_prof_hot(pc); }
                const uint32_t status = block.fn(&st);
                const uint32_t next = (uint32_t)st.cia;
                if (status == PPU_JIT_CONTINUE) {
                    pc = next;
                    if (pc == return_lr) { state_to_ctx(&st, ctx); return; }
                    continue;
                }
                if (status == PPU_JIT_SYSCALL) {
                    state_to_ctx(&st, ctx);
                    lv2_syscall(ctx);
                    state_from_ctx(ctx, &st);
                    pc = next + 4;
                    continue;
                }
                if (status == PPU_JIT_UNSUPPORTED) {
                    pc = next;
                    /* one interpreter step below, then try JIT again */
                } else {
                    fprintf(stderr, "[ppu-jit] unexpected status %u at pc=0x%08X\n", status, pc);
                    state_to_ctx(&st, ctx);
                    return;
                }
            }
            /* One interpreter instruction for an unsupported JIT op or failed block. */
            if (prof_on) {
                ppu_prof_inc(&s_prof_fallback);
                PpuInsn pin;
                if (ppu_decode(vm_read32(pc), pc, &pin) && pin.op <= PPU_OP_VMX)
                    ppu_prof_inc(&s_prof_fb_ops[pin.op]);
            }
            PpuStop stop;
            ppu_interp_run(&st, &mem, pc, return_lr, 1, &stop);
            total_steps += stop.steps;
            if (stop.reason == PPU_STOP_RETURN) { state_to_ctx(&st, ctx); return; }
            if (stop.reason == PPU_STOP_SYSCALL) {
                state_to_ctx(&st, ctx);
                lv2_syscall(ctx);
                state_from_ctx(ctx, &st);
                pc = stop.pc + 4;
                continue;
            }
            if (stop.reason == PPU_STOP_STEP_LIMIT) {
                pc = stop.pc;
                if (pc == return_lr) { state_to_ctx(&st, ctx); return; }
                continue;
            }
            if (stop.reason == PPU_STOP_UNSUPPORTED)
                fprintf(stderr, "[ppu-jit] interpreter fallback unsupported op raw=0x%08X (%s) at pc=0x%08X tid=%llu\n",
                        stop.raw, ppu_op_name(stop.insn.op), stop.pc,
                        (unsigned long long)ctx->thread_id);
            else if (stop.reason == PPU_STOP_FAULT)
                fprintf(stderr, "[ppu-jit] memory fault at pc=0x%08X tid=%llu\n",
                        stop.pc, (unsigned long long)ctx->thread_id);
            else
                fprintf(stderr, "[ppu-jit] stop reason=%d at pc=0x%08X tid=%llu\n",
                        (int)stop.reason, stop.pc, (unsigned long long)ctx->thread_id);
            state_to_ctx(&st, ctx);
            return;
        }

        PpuStop stop;
        ppu_interp_run(&st, &mem, pc, return_lr, 2000000, &stop);
        total_steps += stop.steps;
        if (stop.reason == PPU_STOP_RETURN) {
            state_to_ctx(&st, ctx);
            return;
        }
        if (stop.reason == PPU_STOP_SYSCALL) {
            if (getenv("DCP3_INTERP_TRACE")) fprintf(stderr, "[ppu-interp] syscall pc=0x%08X lr=0x%08X\n", stop.pc, (uint32_t)st.lr);
            state_to_ctx(&st, ctx);
            lv2_syscall(ctx);
            state_from_ctx(ctx, &st);
            pc = stop.pc + 4;
            continue;
        }
        if (stop.reason == PPU_STOP_STEP_LIMIT) {
            pc = stop.pc;
            continue;
        }
        if (stop.reason == PPU_STOP_UNSUPPORTED) {
            fprintf(stderr,
                    "[ppu-interp] unsupported op raw=0x%08X (%s) at pc=0x%08X "
                    "tid=%llu steps=%llu\n",
                    stop.raw, ppu_op_name(stop.insn.op), stop.pc,
                    (unsigned long long)ctx->thread_id,
                    (unsigned long long)(total_steps + stop.steps));
        } else if (stop.reason == PPU_STOP_FAULT) {
            fprintf(stderr,
                    "[ppu-interp] memory fault at pc=0x%08X tid=%llu\n",
                    stop.pc, (unsigned long long)ctx->thread_id);
        } else {
            fprintf(stderr,
                    "[ppu-interp] stop reason=%d at pc=0x%08X tid=%llu\n",
                    (int)stop.reason, stop.pc,
                    (unsigned long long)ctx->thread_id);
        }
        state_to_ctx(&st, ctx);
        return;
    }
}

}

extern "C" int dcps3_ppu_interp_enabled(void)
{
    const char* e = getenv("DCP3_PPU_INTERP");
    return e && *e && strcmp(e, "0") != 0;
}

extern "C" int dcps3_ppu_interp_install(const char* eboot_path, uint32_t entry_opd)
{
    if (s_installed) return 1;
    if (!eboot_path || !*eboot_path) return 0;
    Dcps3GuestImage img;
    std::string err;
    if (!dcps3_guest_image_load(eboot_path, &img, &err)) {
        fprintf(stderr, "[ppu-interp] EBOOT parse failed: %s\n", err.c_str());
        return 0;
    }
    s_code_set.reserve(img.functions.size() * 2 + 1);
    s_prof_funcs.clear();
    s_prof_funcs.reserve(img.functions.size());
    for (const auto& f : img.functions) {
        if (!f.start) continue;
        s_code_set.insert(f.start);
        if (f.end > f.start) s_prof_funcs.push_back({f.start, f.end});
        ppu_register_function(f.start, ppu_interp_entry);
    }
    std::sort(s_prof_funcs.begin(), s_prof_funcs.end(),
              [](const PpuFuncRange& a, const PpuFuncRange& b) { return a.start < b.start; });
    uint32_t code = 0, toc = 0;
    if (entry_opd && ppu_opd_resolve(entry_opd, &code, &toc) && code) {
        s_main_code = code;
    } else if (img.entry_code) {
        s_main_code = img.entry_code;
    }
    if (s_main_code && !s_code_set.count(s_main_code)) {
        s_code_set.insert(s_main_code);
        ppu_register_function(s_main_code, ppu_interp_entry);
    }
    for (const auto& imp : img.imports) {
        if (imp.stub && imp.nid) {
            s_imports.emplace(imp.stub, imp.nid);
            if (imp.stub < s_import_lo) s_import_lo = imp.stub;
            if (imp.stub > s_import_hi) s_import_hi = imp.stub;
        }
    }
    s_installed = 1;
    fprintf(stderr,
            "[ppu-interp] enabled: functions=%zu imports=%zu entry=0x%08X\n",
            s_code_set.size(), s_imports.size(), s_main_code);
    fflush(stderr);
    return 1;
}

extern "C" void dcps3_ppu_interp_shim(void* vctx)
{
    ppu_context* ctx = (ppu_context*)vctx;
    if (!ctx || !s_installed) return;
    uint32_t code = (uint32_t)ctx->cia;
    if (!code) {
        code = s_main_code;
    } else if (!s_code_set.count(code)) {
        uint32_t c = 0, t = 0;
        if (ppu_opd_resolve(code, &c, &t) && c) {
            if (t) ctx->gpr[2] = t;
            code = c;
        }
    }
    if (!code) return;
    run_from_pc(ctx, code);
}
