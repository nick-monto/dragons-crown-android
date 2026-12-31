#include "ppu_jit.h"
#include "ppu_vmx_exec.h"

#include "a64_emit.h"
#include "jit_code_mem.h"

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <limits>

/* Memory helpers live in ppu_runtime.cpp so the JIT shares the runtime's
 * big-endian / reservation / SPU-coherence accessors. */
extern "C" {
extern uint8_t* vm_base;
extern unsigned char g_ppu_vm_page[65536];
extern const unsigned char* g_spu_coh_bits;
uint64_t dcps3_jit_mem_read(uint32_t ea, uint32_t width, uint32_t sign_ext);
void     dcps3_jit_mem_write(uint32_t ea, uint32_t width, uint64_t value);
void dcps3_ppu_reservation_open(PpuState*, uint32_t, uint64_t)
    __attribute__((weak));
int dcps3_ppu_store_conditional32(PpuState*, uint32_t, uint32_t, uint32_t)
    __attribute__((weak));
int dcps3_ppu_store_conditional64(PpuState*, uint32_t, uint64_t, uint64_t)
    __attribute__((weak));
void dcps3_ppu_prof_slow(uint16_t op, int is_fp)
    __attribute__((weak));
void dcps3_ppu_prof_vmx_slow(uint32_t raw, uint32_t ea)
    __attribute__((weak));
}

static bool vmx_mem_read(void*, uint32_t ea, void* out, size_t n)
{
    uint8_t* d = (uint8_t*)out;
    size_t i = 0;
    while (n - i >= 8) {
        const uint64_t v = dcps3_jit_mem_read(ea + (uint32_t)i, 8, 0);
        d[i] = (uint8_t)(v >> 56); d[i + 1] = (uint8_t)(v >> 48);
        d[i + 2] = (uint8_t)(v >> 40); d[i + 3] = (uint8_t)(v >> 32);
        d[i + 4] = (uint8_t)(v >> 24); d[i + 5] = (uint8_t)(v >> 16);
        d[i + 6] = (uint8_t)(v >> 8); d[i + 7] = (uint8_t)v;
        i += 8;
    }
    while (n - i >= 4) {
        const uint32_t v = (uint32_t)dcps3_jit_mem_read(ea + (uint32_t)i, 4, 0);
        d[i] = (uint8_t)(v >> 24); d[i + 1] = (uint8_t)(v >> 16);
        d[i + 2] = (uint8_t)(v >> 8); d[i + 3] = (uint8_t)v;
        i += 4;
    }
    while (n - i >= 2) {
        const uint16_t v = (uint16_t)dcps3_jit_mem_read(ea + (uint32_t)i, 2, 0);
        d[i] = (uint8_t)(v >> 8); d[i + 1] = (uint8_t)v;
        i += 2;
    }
    while (i < n) {
        d[i] = (uint8_t)dcps3_jit_mem_read(ea + (uint32_t)i, 1, 0);
        i++;
    }
    return true;
}

namespace { bool fast_store_ok(); }

static bool fast_store_line_ok(uint32_t ea)
{
    if (!fast_store_ok()) return false;
    const unsigned char pg = g_ppu_vm_page[ea >> 16];
    if (pg & 8u) return true;
    if ((pg & 6u) != 6u) return false;
    const unsigned char* bits = g_spu_coh_bits;
    if (!bits) return true;
    const uint32_t line = ea >> 7;
    return ((bits[line >> 3] >> (line & 7)) & 1u) == 0;
}

static bool vmx_mem_write(void*, uint32_t ea, const void* in, size_t n)
{
    const uint8_t* d = (const uint8_t*)in;
    size_t i = 0;
    while (n - i >= 8) {
        const uint32_t a = ea + (uint32_t)i;
        if (fast_store_line_ok(a)) {
            memcpy(vm_base + a, d + i, 8);
        } else {
            const uint64_t v = ((uint64_t)d[i] << 56) | ((uint64_t)d[i + 1] << 48) |
                               ((uint64_t)d[i + 2] << 40) | ((uint64_t)d[i + 3] << 32) |
                               ((uint64_t)d[i + 4] << 24) | ((uint64_t)d[i + 5] << 16) |
                               ((uint64_t)d[i + 6] << 8) | d[i + 7];
            dcps3_jit_mem_write(a, 8, v);
        }
        i += 8;
    }
    while (n - i >= 4) {
        const uint32_t a = ea + (uint32_t)i;
        if (fast_store_line_ok(a)) {
            memcpy(vm_base + a, d + i, 4);
        } else {
            const uint32_t v = ((uint32_t)d[i] << 24) | ((uint32_t)d[i + 1] << 16) |
                               ((uint32_t)d[i + 2] << 8) | d[i + 3];
            dcps3_jit_mem_write(a, 4, v);
        }
        i += 4;
    }
    while (n - i >= 2) {
        const uint32_t a = ea + (uint32_t)i;
        if (fast_store_line_ok(a)) {
            memcpy(vm_base + a, d + i, 2);
        } else {
            const uint16_t v = (uint16_t)(((uint16_t)d[i] << 8) | d[i + 1]);
            dcps3_jit_mem_write(a, 2, v);
        }
        i += 2;
    }
    while (i < n) {
        const uint32_t a = ea + (uint32_t)i;
        if (fast_store_line_ok(a)) memcpy(vm_base + a, d + i, 1);
        else dcps3_jit_mem_write(a, 1, d[i]);
        i++;
    }
    return true;
}

extern "C" void dcps3_jit_vmx_slow(PpuState* st, uint32_t raw)
{
    PpuInsn in;
    ppu_decode(raw, 0, &in);
    if (dcps3_ppu_prof_slow) dcps3_ppu_prof_slow((uint16_t)PPU_OP_VMX, 0);
    if (dcps3_ppu_prof_vmx_slow) {
        uint32_t ea = 0;
        if ((raw >> 26) == 31u)
            ea = (uint32_t)((in.ra ? st->gpr[in.ra] : 0) + st->gpr[in.rb]);
        dcps3_ppu_prof_vmx_slow(raw, ea);
    }
    PpuMemory mem;
    mem.read = vmx_mem_read;
    mem.write = vmx_mem_write;
    bool fault = false;
    ppu_vmx_exec(st, &mem, in, &fault);
}

namespace {

constexpr uint32_t kXerSo = 1u << 31;

uint32_t gpr_off(int r) { return (uint32_t)offsetof(PpuState, gpr) + (uint32_t)r * 8u; }
bool fast_store_ok()
{
    if (!vm_base) return false;
    static int ok = -1;
    if (ok < 0)
        ok = (!getenv("PPU_WWATCH") && !getenv("PPU_RESV_STORE")) ? 1 : 0;
    return ok != 0;
}
constexpr uint32_t kCrOff = (uint32_t)offsetof(PpuState, cr);
constexpr uint32_t kLrOff = (uint32_t)offsetof(PpuState, lr);
constexpr uint32_t kCtrOff = (uint32_t)offsetof(PpuState, ctr);
constexpr uint32_t kXerOff = (uint32_t)offsetof(PpuState, xer);
constexpr uint32_t kVrsaveOff = (uint32_t)offsetof(PpuState, vrsave);
constexpr uint32_t kVscrOff = (uint32_t)offsetof(PpuState, vscr);
alignas(16) static const uint8_t kVmxIota[16] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
};
constexpr uint32_t kCiaOff = (uint32_t)offsetof(PpuState, cia);

uint32_t cr_shift(int bf) { return (uint32_t)((7 - bf) * 4); }
void cr_set_field(PpuState* st, int bf, uint32_t v)
{
    const uint32_t sh = cr_shift(bf);
    st->cr = (st->cr & ~(0xfu << sh)) | ((v & 0xfu) << sh);
}

void compare_values(PpuState* st, uint32_t bf, uint32_t lbit,
                    uint32_t is_unsigned, uint64_t a, uint64_t b)
{
    uint32_t c;
    if (is_unsigned) {
        const uint64_t ua = lbit ? a : (uint32_t)a;
        const uint64_t ub = lbit ? b : (uint32_t)b;
        c = (ua < ub) ? 8u : (ua > ub) ? 4u : 2u;
    } else {
        const int64_t sa = lbit ? (int64_t)a : (int64_t)(int32_t)a;
        const int64_t sb = lbit ? (int64_t)b : (int64_t)(int32_t)b;
        c = (sa < sb) ? 8u : (sa > sb) ? 4u : 2u;
    }
    cr_set_field(st, (int)bf, c | ((st->xer & kXerSo) ? 1u : 0u));
}

constexpr uint32_t kXerCa = 1u << 29;
uint32_t cr_get_field(const PpuState* st, int bf)
{
    return (st->cr >> cr_shift(bf)) & 0xfu;
}
int cr_bit(const PpuState* st, int bt)
{
    return (int)((st->cr >> (31 - bt)) & 1u);
}
void cr_set_bit(PpuState* st, int bt, int v)
{
    uint32_t m = 1u << (31 - bt);
    st->cr = (st->cr & ~m) | (v ? m : 0u);
}
void set_cr0_value(PpuState* st, int64_t v)
{
    uint32_t c = (v < 0) ? 8u : (v > 0) ? 4u : 2u;
    cr_set_field(st, 0, c | ((st->xer & kXerSo) ? 1u : 0u));
}
void xer_set_ca(PpuState* st, uint32_t ca)
{
    st->xer = (st->xer & ~kXerCa) | (ca ? kXerCa : 0u);
}
uint32_t xer_ca(const PpuState* st) { return (st->xer >> 29) & 1u; }
void emit_set_ca_w12(A64Builder& b)
{
    b.ldr_uoff(false, 10, 19, kXerOff);
    b.mov_imm32(11, ~(1u << 29));
    b.and_reg(false, 10, 10, 11);
    b.lsl_imm(false, 12, 12, 29);
    b.orr_reg(false, 10, 10, 12);
    b.str_uoff(false, 10, 19, kXerOff);
}
void emit_set_cr0_x9(A64Builder& b)
{
    b.subs_reg(true, 31, 9, 31);          /* flags from result - 0 */
    b.cset(false, 11, 12);                /* GT */
    b.lsl_imm(false, 11, 11, 2);
    b.cset(false, 12, 0);                 /* EQ */
    b.lsl_imm(false, 12, 12, 1);
    b.orr_reg(false, 11, 11, 12);
    b.cset(false, 12, 11);                /* LT */
    b.lsl_imm(false, 12, 12, 3);
    b.orr_reg(false, 11, 11, 12);
    b.ldr_uoff(false, 12, 19, kXerOff);
    b.lsr_imm(false, 12, 12, 31);         /* XER[SO] -> CR0[SO] bit */
    b.orr_reg(false, 11, 11, 12);
    b.lsl_imm(false, 11, 11, 28);
    b.ldr_uoff(false, 12, 19, kCrOff);
    b.mov_imm32(13, 0x0FFFFFFFu);
    b.and_reg(false, 12, 12, 13);
    b.orr_reg(false, 12, 12, 11);
    b.str_uoff(false, 12, 19, kCrOff);
}
void emit_rotl64_reg_imm(A64Builder& b, int reg, unsigned sh)
{
    sh &= 63u;
    if (sh) b.ror_imm(true, reg, reg, (64u - sh) & 63u);
}
uint64_t rlw_mask_word(int mb, int me)
{
    const int x = mb + 32, y = me + 32;
    return (x <= y) ? ((~0ull >> x) & (~0ull << (63 - y)))
                    : ((~0ull >> x) | (~0ull << (63 - y)));
}
uint64_t rotl64(uint64_t v, unsigned n)
{
    n &= 63u;
    return n ? ((v << n) | (v >> (64 - n))) : v;
}
uint64_t mask64(int mb, int me)
{
    uint64_t m;
    if (mb <= me) {
        m = (mb == 0) ? ~0ull : (~0ull >> mb);
        m &= (me == 63) ? ~0ull : (~0ull << (63 - me));
    } else {
        m = (~0ull >> mb) | (~0ull << (63 - me));
    }
    return m;
}
uint64_t rlw64(uint64_t rs, int sh, int mb, int me, uint64_t ra, bool insert)
{
    uint32_t w = (uint32_t)rs;
    sh &= 31;
    uint32_t rw = sh ? ((w << sh) | (w >> (32 - sh))) : w;
    uint64_t r = ((uint64_t)rw << 32) | rw;
    int x = mb + 32, y = me + 32;
    uint64_t m = (x <= y) ? ((~0ull >> x) & (~0ull << (63 - y)))
                          : ((~0ull >> x) | (~0ull << (63 - y)));
    return insert ? ((r & m) | (ra & ~m)) : (r & m);
}
int64_t sraw(PpuState* st, int32_t rs, int n)
{
    int sh = n & 0x3f;
    uint32_t so = (sh == 0) ? 0u : (sh >= 32) ? (uint32_t)rs
                  : ((uint32_t)rs & ((1u << sh) - 1u));
    st->xer = (st->xer & ~kXerCa) | ((rs < 0 && so != 0u) ? kXerCa : 0u);
    return (int64_t)((sh >= 32) ? (rs >> 31) : (rs >> sh));
}
int64_t srad(PpuState* st, int64_t rs, int n)
{
    int sh = n & 0x7f;
    uint64_t so = (sh == 0) ? 0ull : (sh >= 64) ? (uint64_t)rs
                   : ((uint64_t)rs & ((1ull << sh) - 1ull));
    st->xer = (st->xer & ~kXerCa) | ((rs < 0 && so != 0ull) ? kXerCa : 0u);
    return (sh >= 64) ? (rs >> 63) : (rs >> sh);
}

} // namespace

extern "C" void dcps3_jit_int_slow(PpuState* st, uint32_t raw)
{
    PpuInsn in;
    ppu_decode(raw, 0, &in);
    if (dcps3_ppu_prof_slow) dcps3_ppu_prof_slow((uint16_t)in.op, 0);
    switch (in.op) {
    case PPU_OP_MCRF:
        cr_set_field(st, in.cr_bt >> 2, cr_get_field(st, in.cr_ba >> 2));
        break;
    case PPU_OP_CRAND:
    case PPU_OP_CROR:
    case PPU_OP_CRXOR:
    case PPU_OP_CRNOR:
    case PPU_OP_CRNAND:
    case PPU_OP_CREQV:
    case PPU_OP_CRANDC:
    case PPU_OP_CRORC: {
        int a = cr_bit(st, in.cr_ba), b = cr_bit(st, in.cr_bb), v = 0;
        switch (in.op) {
        case PPU_OP_CRAND: v = a & b; break;
        case PPU_OP_CROR: v = a | b; break;
        case PPU_OP_CRXOR: v = a ^ b; break;
        case PPU_OP_CRNOR: v = ~(a | b) & 1; break;
        case PPU_OP_CRNAND: v = ~(a & b) & 1; break;
        case PPU_OP_CREQV: v = ~(a ^ b) & 1; break;
        case PPU_OP_CRANDC: v = a & (b ^ 1); break;
        default: v = a | (b ^ 1); break;
        }
        cr_set_bit(st, in.cr_bt, v);
        break;
    }
    case PPU_OP_LWARX: {
        uint32_t ea = (uint32_t)((in.ra ? st->gpr[in.ra] : 0) + st->gpr[in.rb]);
        const uint32_t v = (uint32_t)dcps3_jit_mem_read(ea, 4, 0);
        st->gpr[in.rd] = v;
        if (dcps3_ppu_reservation_open) dcps3_ppu_reservation_open(st, ea, v);
        else { st->reserve_addr = ea; st->reserve_value = v; st->reserve_valid = 1; }
        break;
    }
    case PPU_OP_LDARX: {
        uint32_t ea = (uint32_t)((in.ra ? st->gpr[in.ra] : 0) + st->gpr[in.rb]);
        const uint64_t v = dcps3_jit_mem_read(ea, 8, 0);
        st->gpr[in.rd] = v;
        if (dcps3_ppu_reservation_open) dcps3_ppu_reservation_open(st, ea, v);
        else { st->reserve_addr = ea; st->reserve_value = v; st->reserve_valid = 1; }
        break;
    }
    case PPU_OP_STWCX: {
        uint32_t ea = (uint32_t)((in.ra ? st->gpr[in.ra] : 0) + st->gpr[in.rb]);
        int ok = 0;
        if (st->reserve_valid && st->reserve_addr == ea) {
            const uint32_t expected = (uint32_t)st->reserve_value;
            const uint32_t val = (uint32_t)st->gpr[in.rd];
            if (dcps3_ppu_store_conditional32) {
                ok = dcps3_ppu_store_conditional32(st, ea, expected, val);
            } else if ((uint32_t)dcps3_jit_mem_read(ea, 4, 0) == expected) {
                dcps3_jit_mem_write(ea, 4, val);
                ok = 1;
            }
        }
        cr_set_field(st, 0, (ok ? 2u : 0u) | ((st->xer & kXerSo) ? 1u : 0u));
        st->reserve_valid = 0;
        break;
    }
    case PPU_OP_STDCX: {
        uint32_t ea = (uint32_t)((in.ra ? st->gpr[in.ra] : 0) + st->gpr[in.rb]);
        int ok = 0;
        if (st->reserve_valid && st->reserve_addr == ea) {
            if (dcps3_ppu_store_conditional64) {
                ok = dcps3_ppu_store_conditional64(st, ea, st->reserve_value, st->gpr[in.rd]);
            } else if (dcps3_jit_mem_read(ea, 8, 0) == st->reserve_value) {
                dcps3_jit_mem_write(ea, 8, st->gpr[in.rd]);
                ok = 1;
            }
        }
        cr_set_field(st, 0, (ok ? 2u : 0u) | ((st->xer & kXerSo) ? 1u : 0u));
        st->reserve_valid = 0;
        break;
    }
    case PPU_OP_ADDIC: {
        uint64_t a = st->gpr[in.ra];
        uint64_t r = a + (uint64_t)(int64_t)in.simm;
        st->gpr[in.rd] = r;
        xer_set_ca(st, r < a);
        break;
    }
    case PPU_OP_ADDIC_DOT: {
        uint64_t a = st->gpr[in.ra];
        uint64_t r = a + (uint64_t)(int64_t)in.simm;
        st->gpr[in.rd] = r;
        xer_set_ca(st, r < a);
        set_cr0_value(st, (int64_t)r);
        break;
    }
    case PPU_OP_SUBFIC: {
        uint64_t a = st->gpr[in.ra];
        uint64_t b = (uint64_t)(int64_t)in.simm;
        st->gpr[in.rd] = b - a;
        xer_set_ca(st, b >= a);
        break;
    }
    case PPU_OP_ADDC: {
        uint64_t a = st->gpr[in.ra], b = st->gpr[in.rb];
        uint64_t r = a + b;
        st->gpr[in.rd] = r;
        xer_set_ca(st, r < a);
        break;
    }
    case PPU_OP_ADDE: {
        uint64_t ca = xer_ca(st), a = st->gpr[in.ra], b = st->gpr[in.rb];
        uint64_t s1 = a + b, co = s1 < a;
        uint64_t r = s1 + ca;
        co |= r < s1;
        st->gpr[in.rd] = r;
        xer_set_ca(st, (uint32_t)co);
        break;
    }
    case PPU_OP_ADDME: {
        uint64_t ca = xer_ca(st), a = st->gpr[in.ra], b = ~0ull;
        uint64_t s1 = a + b, co = s1 < a;
        uint64_t r = s1 + ca;
        co |= r < s1;
        st->gpr[in.rd] = r;
        xer_set_ca(st, (uint32_t)co);
        break;
    }
    case PPU_OP_ADDZE: {
        uint64_t ca = xer_ca(st), a = st->gpr[in.ra];
        uint64_t r = a + ca;
        st->gpr[in.rd] = r;
        xer_set_ca(st, r < a);
        break;
    }
    case PPU_OP_SUBFC: {
        uint64_t a = ~st->gpr[in.ra], b = st->gpr[in.rb];
        uint64_t s1 = a + b, co = s1 < a;
        uint64_t r = s1 + 1;
        co |= r < s1;
        st->gpr[in.rd] = r;
        xer_set_ca(st, (uint32_t)co);
        break;
    }
    case PPU_OP_SUBFE: {
        uint64_t ca = xer_ca(st), a = ~st->gpr[in.ra], b = st->gpr[in.rb];
        uint64_t s1 = a + b, co = s1 < a;
        uint64_t r = s1 + ca;
        co |= r < s1;
        st->gpr[in.rd] = r;
        xer_set_ca(st, (uint32_t)co);
        break;
    }
    case PPU_OP_SUBFME: {
        uint64_t ca = xer_ca(st), a = ~st->gpr[in.ra], b = ~0ull;
        uint64_t s1 = a + b, co = s1 < a;
        uint64_t r = s1 + ca;
        co |= r < s1;
        st->gpr[in.rd] = r;
        xer_set_ca(st, (uint32_t)co);
        break;
    }
    case PPU_OP_SUBFZE: {
        uint64_t ca = xer_ca(st), a = ~st->gpr[in.ra];
        uint64_t r = a + ca;
        st->gpr[in.rd] = r;
        xer_set_ca(st, (ca && r == 0));
        break;
    }
    case PPU_OP_MULHW:
        st->gpr[in.rd] = (uint64_t)(int64_t)(int32_t)
            (((int64_t)(int32_t)st->gpr[in.ra] * (int64_t)(int32_t)st->gpr[in.rb]) >> 32);
        break;
    case PPU_OP_MULHWU:
        st->gpr[in.rd] = (uint32_t)(((uint64_t)(uint32_t)st->gpr[in.ra] *
                                     (uint64_t)(uint32_t)st->gpr[in.rb]) >> 32);
        break;
    case PPU_OP_MULHD: {
        __int128 p = (__int128)(int64_t)st->gpr[in.ra] * (__int128)(int64_t)st->gpr[in.rb];
        st->gpr[in.rd] = (uint64_t)(p >> 64);
        break;
    }
    case PPU_OP_MULHDU: {
        unsigned __int128 p = (unsigned __int128)st->gpr[in.ra] * st->gpr[in.rb];
        st->gpr[in.rd] = (uint64_t)(p >> 64);
        break;
    }
    case PPU_OP_DIVW: {
        int32_t a = (int32_t)st->gpr[in.ra], b = (int32_t)st->gpr[in.rb];
        st->gpr[in.rd] = (b == 0 || (a == std::numeric_limits<int32_t>::min() && b == -1))
                         ? 0u : (uint32_t)(a / b);
        break;
    }
    case PPU_OP_DIVWU: {
        uint32_t a = (uint32_t)st->gpr[in.ra], b = (uint32_t)st->gpr[in.rb];
        st->gpr[in.rd] = b ? (uint32_t)(a / b) : 0u;
        break;
    }
    case PPU_OP_DIVD: {
        int64_t a = (int64_t)st->gpr[in.ra], b = (int64_t)st->gpr[in.rb];
        st->gpr[in.rd] = (b == 0 || (a == std::numeric_limits<int64_t>::min() && b == -1))
                         ? 0u : (uint64_t)(a / b);
        break;
    }
    case PPU_OP_DIVDU: {
        uint64_t b = st->gpr[in.rb];
        st->gpr[in.rd] = b ? st->gpr[in.ra] / b : 0u;
        break;
    }
    case PPU_OP_NAND: st->gpr[in.ra] = ~(st->gpr[in.rd] & st->gpr[in.rb]); break;
    case PPU_OP_NOR:  st->gpr[in.ra] = ~(st->gpr[in.rd] | st->gpr[in.rb]); break;
    case PPU_OP_EQV:  st->gpr[in.ra] = ~(st->gpr[in.rd] ^ st->gpr[in.rb]); break;
    case PPU_OP_ANDC: st->gpr[in.ra] = st->gpr[in.rd] & ~st->gpr[in.rb]; break;
    case PPU_OP_ORC:  st->gpr[in.ra] = st->gpr[in.rd] | ~st->gpr[in.rb]; break;
    case PPU_OP_CNTLZW:
        st->gpr[in.ra] = (uint32_t)st->gpr[in.rd]
                         ? (uint32_t)__builtin_clz((uint32_t)st->gpr[in.rd]) : 32u;
        break;
    case PPU_OP_CNTLZD:
        st->gpr[in.ra] = st->gpr[in.rd]
                         ? (uint64_t)__builtin_clzll(st->gpr[in.rd]) : 64u;
        break;
    case PPU_OP_SLW:
        st->gpr[in.ra] = (st->gpr[in.rb] & 0x20) ? 0u :
                         (uint64_t)((uint32_t)st->gpr[in.rd] << (st->gpr[in.rb] & 0x1f));
        break;
    case PPU_OP_SRW:
        st->gpr[in.ra] = (st->gpr[in.rb] & 0x20) ? 0u :
                         (uint64_t)((uint32_t)st->gpr[in.rd] >> (st->gpr[in.rb] & 0x1f));
        break;
    case PPU_OP_SRAW:
        st->gpr[in.ra] = (uint64_t)sraw(st, (int32_t)st->gpr[in.rd], (int)(st->gpr[in.rb] & 0x3f));
        break;
    case PPU_OP_SRAWI:
        st->gpr[in.ra] = (uint64_t)sraw(st, (int32_t)st->gpr[in.rd], in.sh);
        break;
    case PPU_OP_SLD:
        st->gpr[in.ra] = (st->gpr[in.rb] & 0x40) ? 0u :
                         (st->gpr[in.rd] << (st->gpr[in.rb] & 0x3f));
        break;
    case PPU_OP_SRD:
        st->gpr[in.ra] = (st->gpr[in.rb] & 0x40) ? 0u :
                         (st->gpr[in.rd] >> (st->gpr[in.rb] & 0x3f));
        break;
    case PPU_OP_SRAD:
        st->gpr[in.ra] = (uint64_t)srad(st, (int64_t)st->gpr[in.rd], (int)(st->gpr[in.rb] & 0x7f));
        break;
    case PPU_OP_SRADI:
        st->gpr[in.ra] = (uint64_t)srad(st, (int64_t)st->gpr[in.rd], in.sh);
        break;
    case PPU_OP_RLWINM:
        st->gpr[in.ra] = rlw64(st->gpr[in.rd], in.sh, in.mb, in.me, 0, false);
        break;
    case PPU_OP_RLWIMI:
        st->gpr[in.ra] = rlw64(st->gpr[in.rd], in.sh, in.mb, in.me, st->gpr[in.ra], true);
        break;
    case PPU_OP_RLWNM:
        st->gpr[in.ra] = rlw64(st->gpr[in.rd], (int)(st->gpr[in.rb] & 31), in.mb, in.me, 0, false);
        break;
    case PPU_OP_RLDICL:
        st->gpr[in.ra] = rotl64(st->gpr[in.rd], in.sh) & mask64(in.mb, 63);
        break;
    case PPU_OP_RLDICR:
        st->gpr[in.ra] = rotl64(st->gpr[in.rd], in.sh) & mask64(0, in.mb);
        break;
    case PPU_OP_RLDIC:
        st->gpr[in.ra] = rotl64(st->gpr[in.rd], in.sh) & mask64(in.mb, 63 - in.sh);
        break;
    case PPU_OP_RLDIMI: {
        uint64_t m = mask64(in.mb, 63 - in.sh);
        st->gpr[in.ra] = (rotl64(st->gpr[in.rd], in.sh) & m) | (st->gpr[in.ra] & ~m);
        break;
    }
    case PPU_OP_RLDCL:
        st->gpr[in.ra] = rotl64(st->gpr[in.rd], (unsigned)(st->gpr[in.rb] & 63)) & mask64(in.mb, 63);
        break;
    case PPU_OP_RLDCR:
        st->gpr[in.ra] = rotl64(st->gpr[in.rd], (unsigned)(st->gpr[in.rb] & 63)) & mask64(0, in.mb);
        break;
    default:
        break;
    }
}

extern "C" void dcps3_jit_fp_slow(PpuState* st, uint32_t raw)
{
    PpuInsn in;
    ppu_decode(raw, 0, &in);
    if (dcps3_ppu_prof_slow) dcps3_ppu_prof_slow((uint16_t)in.op, 1);
    auto ea_disp = [&]() -> uint32_t {
        return (uint32_t)((in.ra ? st->gpr[in.ra] : 0) + (int64_t)in.simm);
    };
    auto ea_idx = [&]() -> uint32_t {
        return (uint32_t)((in.ra ? st->gpr[in.ra] : 0) + st->gpr[in.rb]);
    };
    switch (in.op) {
    case PPU_OP_LFS: case PPU_OP_LFSU: case PPU_OP_LFSX: case PPU_OP_LFSUX: {
        uint32_t ea = (in.op == PPU_OP_LFS || in.op == PPU_OP_LFSU) ? ea_disp() : ea_idx();
        uint32_t bits = (uint32_t)dcps3_jit_mem_read(ea, 4, 0);
        float f; memcpy(&f, &bits, 4);
        st->fpr[in.rd] = (double)f;
        if ((in.op == PPU_OP_LFSU || in.op == PPU_OP_LFSUX) && in.ra) st->gpr[in.ra] = ea;
        break;
    }
    case PPU_OP_LFD: case PPU_OP_LFDU: case PPU_OP_LFDX: case PPU_OP_LFDUX: {
        uint32_t ea = (in.op == PPU_OP_LFD || in.op == PPU_OP_LFDU) ? ea_disp() : ea_idx();
        uint64_t bits = dcps3_jit_mem_read(ea, 8, 0);
        double d; memcpy(&d, &bits, 8);
        st->fpr[in.rd] = d;
        if ((in.op == PPU_OP_LFDU || in.op == PPU_OP_LFDUX) && in.ra) st->gpr[in.ra] = ea;
        break;
    }
    case PPU_OP_STFS: case PPU_OP_STFSU: case PPU_OP_STFSX: case PPU_OP_STFSUX: {
        uint32_t ea = (in.op == PPU_OP_STFS || in.op == PPU_OP_STFSU) ? ea_disp() : ea_idx();
        float f = (float)st->fpr[in.rd];
        uint32_t bits; memcpy(&bits, &f, 4);
        dcps3_jit_mem_write(ea, 4, bits);
        if ((in.op == PPU_OP_STFSU || in.op == PPU_OP_STFSUX) && in.ra) st->gpr[in.ra] = ea;
        break;
    }
    case PPU_OP_STFD: case PPU_OP_STFDU: case PPU_OP_STFDX: case PPU_OP_STFDUX: {
        uint32_t ea = (in.op == PPU_OP_STFD || in.op == PPU_OP_STFDU) ? ea_disp() : ea_idx();
        double d = st->fpr[in.rd];
        uint64_t bits; memcpy(&bits, &d, 8);
        dcps3_jit_mem_write(ea, 8, bits);
        if ((in.op == PPU_OP_STFDU || in.op == PPU_OP_STFDUX) && in.ra) st->gpr[in.ra] = ea;
        break;
    }
    case PPU_OP_STFIWX: {
        uint32_t ea = ea_idx();
        uint64_t bits; memcpy(&bits, &st->fpr[in.rd], 8);
        dcps3_jit_mem_write(ea, 4, (uint32_t)bits);
        break;
    }
    case PPU_OP_FADD: st->fpr[in.rd] = st->fpr[in.ra] + st->fpr[in.rb]; break;
    case PPU_OP_FSUB: st->fpr[in.rd] = st->fpr[in.ra] - st->fpr[in.rb]; break;
    case PPU_OP_FMUL: st->fpr[in.rd] = st->fpr[in.ra] * st->fpr[in.frc]; break;
    case PPU_OP_FDIV: st->fpr[in.rd] = st->fpr[in.ra] / st->fpr[in.rb]; break;
    case PPU_OP_FMADD: st->fpr[in.rd] = std::fma(st->fpr[in.ra], st->fpr[in.frc], st->fpr[in.rb]); break;
    case PPU_OP_FMSUB: st->fpr[in.rd] = std::fma(st->fpr[in.ra], st->fpr[in.frc], -st->fpr[in.rb]); break;
    case PPU_OP_FNMADD: st->fpr[in.rd] = -std::fma(st->fpr[in.ra], st->fpr[in.frc], st->fpr[in.rb]); break;
    case PPU_OP_FNMSUB: st->fpr[in.rd] = -std::fma(st->fpr[in.ra], st->fpr[in.frc], -st->fpr[in.rb]); break;
    case PPU_OP_FADD_S: st->fpr[in.rd] = (double)((float)st->fpr[in.ra] + (float)st->fpr[in.rb]); break;
    case PPU_OP_FSUB_S: st->fpr[in.rd] = (double)((float)st->fpr[in.ra] - (float)st->fpr[in.rb]); break;
    case PPU_OP_FMUL_S: st->fpr[in.rd] = (double)((float)st->fpr[in.ra] * (float)st->fpr[in.frc]); break;
    case PPU_OP_FDIV_S: st->fpr[in.rd] = (double)((float)st->fpr[in.ra] / (float)st->fpr[in.rb]); break;
    case PPU_OP_FMADD_S: st->fpr[in.rd] = (double)std::fma((float)st->fpr[in.ra], (float)st->fpr[in.frc], (float)st->fpr[in.rb]); break;
    case PPU_OP_FMSUB_S: st->fpr[in.rd] = (double)std::fma((float)st->fpr[in.ra], (float)st->fpr[in.frc], -(float)st->fpr[in.rb]); break;
    case PPU_OP_FNMADD_S: st->fpr[in.rd] = -(double)std::fma((float)st->fpr[in.ra], (float)st->fpr[in.frc], (float)st->fpr[in.rb]); break;
    case PPU_OP_FNMSUB_S: st->fpr[in.rd] = -(double)std::fma((float)st->fpr[in.ra], (float)st->fpr[in.frc], -(float)st->fpr[in.rb]); break;
    case PPU_OP_FSQRT: st->fpr[in.rd] = std::sqrt(st->fpr[in.rb]); break;
    case PPU_OP_FSQRT_S: st->fpr[in.rd] = (double)std::sqrt((float)st->fpr[in.rb]); break;
    case PPU_OP_FRSP: st->fpr[in.rd] = (double)(float)st->fpr[in.rb]; break;
    case PPU_OP_FMR: st->fpr[in.rd] = st->fpr[in.rb]; break;
    case PPU_OP_FNEG: st->fpr[in.rd] = -st->fpr[in.rb]; break;
    case PPU_OP_FABS: st->fpr[in.rd] = std::fabs(st->fpr[in.rb]); break;
    case PPU_OP_FNABS: st->fpr[in.rd] = -std::fabs(st->fpr[in.rb]); break;
    case PPU_OP_FCTIW:
    case PPU_OP_FCTIWZ: {
        double d = st->fpr[in.rb];
        int32_t v;
        if (std::isnan(d)) v = 0;
        else if (in.op == PPU_OP_FCTIWZ) {
            if (d >= (double)std::numeric_limits<int32_t>::max()) v = std::numeric_limits<int32_t>::max();
            else if (d <= (double)std::numeric_limits<int32_t>::min()) v = std::numeric_limits<int32_t>::min();
            else v = (int32_t)d;
        } else {
            if (d >= 2147483647.0) v = std::numeric_limits<int32_t>::max();
            else if (d <= -2147483648.0) v = std::numeric_limits<int32_t>::min();
            else v = (int32_t)std::nearbyint(d);
        }
        uint64_t bits = (uint32_t)v;
        memcpy(&st->fpr[in.rd], &bits, 8);
        break;
    }
    case PPU_OP_FCTID:
    case PPU_OP_FCTIDZ: {
        const double d = st->fpr[in.rb];
        uint64_t bits;
        if (std::isnan(d)) bits = 0x8000000000000000ull;
        else {
            const double r = (in.op == PPU_OP_FCTIDZ) ? std::trunc(d) : std::nearbyint(d);
            if (r >= 9223372036854775807.0) bits = 0x7FFFFFFFFFFFFFFFull;
            else if (r <= -9223372036854775808.0) bits = 0x8000000000000000ull;
            else bits = (uint64_t)(int64_t)r;
        }
        memcpy(&st->fpr[in.rd], &bits, 8);
        break;
    }
    case PPU_OP_FCFID: {
        uint64_t bits;
        memcpy(&bits, &st->fpr[in.rb], 8);
        st->fpr[in.rd] = (double)(int64_t)bits;
        break;
    }
    case PPU_OP_FCMPU:
    case PPU_OP_FCMPO: {
        double a = st->fpr[in.ra], b = st->fpr[in.rb];
        uint32_t c = (std::isnan(a) || std::isnan(b)) ? 1u :
                     (a < b) ? 8u : (a > b) ? 4u : 2u;
        cr_set_field(st, in.bf, c);
        break;
    }
    case PPU_OP_FSEL:
        st->fpr[in.rd] = !(st->fpr[in.ra] < 0.0) ? st->fpr[in.frc] : st->fpr[in.rb];
        break;
    default:
        break;
    }
}

extern "C" void dcps3_jit_compare(PpuState* st, uint32_t bf, uint32_t lbit,
                                 uint32_t is_unsigned, uint64_t a, uint64_t b)
{
    compare_values(st, bf, lbit, is_unsigned, a, b);
}

extern "C" void dcps3_jit_set_cr0(PpuState* st, uint64_t value)
{
    const int64_t v = (int64_t)value;
    const uint32_t c = (v < 0) ? 8u : (v > 0) ? 4u : 2u;
    cr_set_field(st, 0, c | ((st->xer & kXerSo) ? 1u : 0u));
}

extern "C" uint32_t dcps3_jit_branch_cond(PpuState* st, uint32_t bo, uint32_t bi)
{
    bool ctr_ok = true, cond_ok = true;
    if (!(bo & 0x04u)) {
        st->ctr = st->ctr - 1;
        ctr_ok = (bo & 0x02u) ? (st->ctr == 0) : (st->ctr != 0);
    }
    if (!(bo & 0x10u)) {
        const int bit = (int)((st->cr >> (31 - (bi & 31u))) & 1u);
        cond_ok = bit == ((bo & 0x08u) ? 1 : 0);
    }
    return (ctr_ok && cond_ok) ? 1u : 0u;
}

extern "C" void dcps3_jit_mtcrf(PpuState* st, uint32_t crm, uint32_t src)
{
    for (int bf = 0; bf < 8; bf++) {
        if (crm & (0x80u >> bf))
            cr_set_field(st, bf, (src >> cr_shift(bf)) & 0xfu);
    }
}

namespace {

uint64_t fn_addr(void* fn)
{
    return (uint64_t)(uintptr_t)fn;
}

void emit_call(A64Builder& b, void* fn)
{
    b.mov_imm64(16, fn_addr(fn));
    b.blr_reg(16);
}

constexpr uint32_t kLocalLoopBudget = 256;

void emit_prologue(A64Builder& b)
{
    b.sub_imm(true, 31, 31, 64);
    b.str_uoff(true, 19, 31, 0);
    b.str_uoff(true, 20, 31, 8);
    b.str_uoff(true, 21, 31, 16);
    b.str_uoff(true, 30, 31, 24);
    b.str_uoff(true, 22, 31, 32);
    b.str_uoff(true, 23, 31, 40);
    b.str_uoff(true, 24, 31, 48);
    b.str_uoff(true, 25, 31, 56);
    b.mov_imm32(23, kLocalLoopBudget); /* x23 = local-loop budget */
    b.mov_reg(19, 0);                 /* x19 = PpuState* */
    b.mov_imm64(21, (uint64_t)(uintptr_t)vm_base); /* x21 = guest VM base */
    b.mov_imm64(22, (uint64_t)(uintptr_t)&g_ppu_vm_page[0]); /* page table */
    b.mov_imm64(24, (uint64_t)(uintptr_t)&g_ppu_jit_chain[0]); /* chain table */
    b.mov_imm32(25, 2654435761u);     /* chain hash multiplier */
}

void emit_epilogue(A64Builder& b)
{
    b.ldr_uoff(true, 19, 31, 0);
    b.ldr_uoff(true, 20, 31, 8);
    b.ldr_uoff(true, 21, 31, 16);
    b.ldr_uoff(true, 30, 31, 24);
    b.ldr_uoff(true, 22, 31, 32);
    b.ldr_uoff(true, 23, 31, 40);
    b.ldr_uoff(true, 24, 31, 48);
    b.ldr_uoff(true, 25, 31, 56);
    b.add_imm(true, 31, 31, 64);
    b.ret();
}

static bool jit_chain_enabled()
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("DCP3_PPU_PROF");
        on = !(e && *e && strcmp(e, "0") != 0);
    }
    return on != 0;
}

/* Tail-chain to the compiled block at the guest PC in w9/x9. A hit restores
 * nothing: the target's chain_fn is its body after prologue and shares this
 * block's frame, so its exit restores the frame once. A miss returns to the C
 * dispatcher, which compiles the target or handles imports/return_lr. */
static void emit_chain_lookup(A64Builder& b)
{
    const size_t miss_zero = b.cbz_placeholder(true, 9, false);
    b.lsr_imm(false, 10, 9, 2);
    b.mul(false, 10, 10, 25);
    b.lsr_imm(false, 10, 10, 16);
    b.lsl_imm(true, 10, 10, 3);
    b.add_reg(true, 11, 24, 10);
    b.ldar_x(11, 11);
    const size_t miss_null = b.cbz_placeholder(true, 11, false);
    b.ldr_uoff(false, 10, 11, 8);
    b.eor_reg(false, 10, 10, 9);
    const size_t miss_pc = b.cbz_placeholder(false, 10, true);
    b.ldr_uoff(true, 12, 11, 0);
    const size_t miss_fn = b.cbz_placeholder(true, 12, false);
    b.br_reg(12);
    const size_t fallback = b.pos();
    b.patch_cbz(miss_zero, fallback);
    b.patch_cbz(miss_null, fallback);
    b.patch_cbz(miss_pc, fallback);
    b.patch_cbz(miss_fn, fallback);
    b.mov_imm32(0, PPU_JIT_CONTINUE);
    emit_epilogue(b);
}

/* Immediate exits know their target PC at compile time, so the chain-table
 * slot is known too; only the dynamic LR/CTR exit needs runtime hashing. */
static void emit_chain_lookup_imm(A64Builder& b, uint32_t pc)
{
    const uint32_t slot = ppu_jit_chain_slot(pc);
    b.mov_imm32(11, slot * 8u);
    b.add_reg(true, 11, 24, 11);
    b.ldar_x(11, 11);
    const size_t miss_null = b.cbz_placeholder(true, 11, false);
    b.ldr_uoff(false, 10, 11, 8);
    b.eor_reg(false, 10, 10, 9);
    const size_t miss_pc = b.cbz_placeholder(false, 10, true);
    b.ldr_uoff(true, 12, 11, 0);
    const size_t miss_fn = b.cbz_placeholder(true, 12, false);
    b.br_reg(12);
    const size_t fallback = b.pos();
    b.patch_cbz(miss_null, fallback);
    b.patch_cbz(miss_pc, fallback);
    b.patch_cbz(miss_fn, fallback);
    b.mov_imm32(0, PPU_JIT_CONTINUE);
    emit_epilogue(b);
}

static void emit_return_imm(A64Builder& b, uint32_t status, uint32_t next_pc)
{
    b.mov_imm32(9, next_pc);
    b.str_uoff(true, 9, 19, kCiaOff);
    b.mov_imm32(0, status);
    emit_epilogue(b);
}

void emit_exit_imm(A64Builder& b, uint32_t status, uint32_t next_pc)
{
    if (status == PPU_JIT_CONTINUE) {
        b.mov_imm32(9, next_pc);
        b.str_uoff(true, 9, 19, kCiaOff);
        if (jit_chain_enabled()) {
            if (next_pc) emit_chain_lookup_imm(b, next_pc);
            else emit_chain_lookup(b);
        } else { b.mov_imm32(0, PPU_JIT_CONTINUE); emit_epilogue(b); }
        return;
    }
    emit_return_imm(b, status, next_pc);
}

void emit_exit_reg(A64Builder& b, uint32_t status, int wreg)
{
    if (status == PPU_JIT_CONTINUE && wreg == 9) {
        b.str_uoff(true, 9, 19, kCiaOff);
        if (jit_chain_enabled()) emit_chain_lookup(b);
        else { b.mov_imm32(0, PPU_JIT_CONTINUE); emit_epilogue(b); }
        return;
    }
    b.str_uoff(true, wreg, 19, kCiaOff);
    b.mov_imm32(0, status);
    emit_epilogue(b);
}

void emit_store_lr(A64Builder& b, uint32_t value)
{
    /* Use x11, not x9: BCLR/BCCTR hold the computed branch target in x9
     * while a link form stores the return address. */
    b.mov_imm32(11, value);
    b.str_uoff(true, 11, 19, kLrOff);
}

void load_gpr_or_zero(A64Builder& b, int xreg, int ppu_reg)
{
    if (ppu_reg == 0) b.movz(xreg, 0, 0, true);
    else b.ldr_uoff(true, xreg, 19, gpr_off(ppu_reg));
}

void store_gpr(A64Builder& b, int xreg, int ppu_reg)
{
    b.str_uoff(true, xreg, 19, gpr_off(ppu_reg));
}

/* Local backward branches are compiled inside one JIT block so tight guest
 * loops do not pay the dispatcher + prologue on every iteration. A bounded
 * budget x23 (callee-saved and saved in the prologue) returns to the
 * dispatcher periodically,
 * preserving cooperative scheduling and safe-point behaviour. */
struct LoopLabels {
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

void emit_local_loop_branch(A64Builder& b, uint32_t target, size_t target_pos)
{
    b.mov_imm32(10, 1);
    b.subs_reg(true, 23, 23, 10);
    const size_t exhausted = b.cbz_placeholder(true, 23, false);
    const size_t loop = b.b_placeholder();
    b.patch_cbz(exhausted, b.pos());
    emit_return_imm(b, PPU_JIT_CONTINUE, target);
    b.patch_b(loop, target_pos);
}

void call_branch_cond(A64Builder& b, const PpuInsn& in)
{
    const uint32_t bo = in.bo;
    /* cond_ok in w9 */
    if (!(bo & 0x10u)) {
        b.ldr_uoff(false, 9, 19, kCrOff);
        const unsigned sh = 31u - (in.bi & 31u);
        if (sh) b.lsr_imm(false, 9, 9, sh);
        b.movz(10, 1, 0, false);
        b.and_reg(false, 9, 9, 10);
        if (!(bo & 0x08u)) b.eor_reg(false, 9, 9, 10);
    } else {
        b.movz(9, 1, 0, false);
    }
    /* ctr_ok in w12 */
    if (!(bo & 0x04u)) {
        b.ldr_uoff(true, 11, 19, kCtrOff);
        b.movz(12, 1, 0, true);
        b.sub_reg(true, 11, 11, 12);
        b.str_uoff(true, 11, 19, kCtrOff);
        b.movz(12, 0, 0, true);
        b.subs_reg(true, 12, 11, 12);
        b.cset(false, 12, (bo & 0x02u) ? 0 : 1);
        b.and_reg(false, 0, 9, 12);
    } else {
        b.mov_wreg(0, 9);
    }
}

/* Emit EA into w9 and preserve its zero-extended value in x20. */
void emit_ea(A64Builder& b, const PpuInsn& in, bool indexed)
{
    load_gpr_or_zero(b, 9, in.ra ? in.ra : 0);
    if (indexed) {
        b.ldr_uoff(true, 10, 19, gpr_off(in.rb));
        b.add_reg(false, 9, 9, 10);
    } else {
        b.mov_imm32(10, (uint32_t)in.simm);
        b.add_reg(false, 9, 9, 10);
    }
    b.mov_wreg(20, 9);                /* x20 = zero-extended EA */
}

bool mem_shape(PpuOp op, bool* load, uint32_t* width, bool* sign, bool* indexed,
               bool* update)
{
    *load = true; *width = 4; *sign = false; *indexed = false; *update = false;
    switch (op) {
    case PPU_OP_LBZ:  *width = 1; break;
    case PPU_OP_LBZU: *width = 1; *update = true; break;
    case PPU_OP_LBZX: *width = 1; *indexed = true; break;
    case PPU_OP_LBZUX:*width = 1; *indexed = true; *update = true; break;
    case PPU_OP_LHZ:  *width = 2; break;
    case PPU_OP_LHZU: *width = 2; *update = true; break;
    case PPU_OP_LHZX: *width = 2; *indexed = true; break;
    case PPU_OP_LHZUX:*width = 2; *indexed = true; *update = true; break;
    case PPU_OP_LHA:  *width = 2; *sign = true; break;
    case PPU_OP_LHAU: *width = 2; *sign = true; *update = true; break;
    case PPU_OP_LHAX: *width = 2; *sign = true; *indexed = true; break;
    case PPU_OP_LHAUX:*width = 2; *sign = true; *indexed = true; *update = true; break;
    case PPU_OP_LWZ:  *width = 4; break;
    case PPU_OP_LWZU: *width = 4; *update = true; break;
    case PPU_OP_LWZX: *width = 4; *indexed = true; break;
    case PPU_OP_LWZUX:*width = 4; *indexed = true; *update = true; break;
    case PPU_OP_LWA:  *width = 4; *sign = true; break;
    case PPU_OP_LWAX: *width = 4; *sign = true; *indexed = true; break;
    case PPU_OP_LWAUX:*width = 4; *sign = true; *indexed = true; *update = true; break;
    case PPU_OP_LD:   *width = 8; break;
    case PPU_OP_LDU:  *width = 8; *update = true; break;
    case PPU_OP_LDX:  *width = 8; *indexed = true; break;
    case PPU_OP_LDUX: *width = 8; *indexed = true; *update = true; break;
    case PPU_OP_STB:  *load = false; *width = 1; break;
    case PPU_OP_STBU: *load = false; *width = 1; *update = true; break;
    case PPU_OP_STBX: *load = false; *width = 1; *indexed = true; break;
    case PPU_OP_STBUX:*load = false; *width = 1; *indexed = true; *update = true; break;
    case PPU_OP_STH:  *load = false; *width = 2; break;
    case PPU_OP_STHU: *load = false; *width = 2; *update = true; break;
    case PPU_OP_STHX: *load = false; *width = 2; *indexed = true; break;
    case PPU_OP_STHUX:*load = false; *width = 2; *indexed = true; *update = true; break;
    case PPU_OP_STW:  *load = false; *width = 4; break;
    case PPU_OP_STWU: *load = false; *width = 4; *update = true; break;
    case PPU_OP_STWX: *load = false; *width = 4; *indexed = true; break;
    case PPU_OP_STWUX:*load = false; *width = 4; *indexed = true; *update = true; break;
    case PPU_OP_STD:  *load = false; *width = 8; break;
    case PPU_OP_STDU: *load = false; *width = 8; *update = true; break;
    case PPU_OP_STDX: *load = false; *width = 8; *indexed = true; break;
    case PPU_OP_STDUX:*load = false; *width = 8; *indexed = true; *update = true; break;
    default: return false;
    }
    return true;
}

uint32_t fpr_off(int r) { return (uint32_t)offsetof(PpuState, fpr) + (uint32_t)r * 8u; }

bool fp_mem_shape(PpuOp op, bool* load, uint32_t* width, bool* indexed,
                  bool* update, bool* is_double)
{
    *load = true; *width = 4; *indexed = false; *update = false; *is_double = false;
    switch (op) {
    case PPU_OP_LFS:   break;
    case PPU_OP_LFSU:  *update = true; break;
    case PPU_OP_LFSX:  *indexed = true; break;
    case PPU_OP_LFSUX: *indexed = true; *update = true; break;
    case PPU_OP_LFD:   *width = 8; *is_double = true; break;
    case PPU_OP_LFDU:  *width = 8; *is_double = true; *update = true; break;
    case PPU_OP_LFDX:  *width = 8; *is_double = true; *indexed = true; break;
    case PPU_OP_LFDUX: *width = 8; *is_double = true; *indexed = true; *update = true; break;
    case PPU_OP_STFS:  *load = false; break;
    case PPU_OP_STFSU: *load = false; *update = true; break;
    case PPU_OP_STFSX: *load = false; *indexed = true; break;
    case PPU_OP_STFSUX:*load = false; *indexed = true; *update = true; break;
    case PPU_OP_STFD:  *load = false; *width = 8; *is_double = true; break;
    case PPU_OP_STFDU: *load = false; *width = 8; *is_double = true; *update = true; break;
    case PPU_OP_STFDX: *load = false; *width = 8; *is_double = true; *indexed = true; break;
    case PPU_OP_STFDUX:*load = false; *width = 8; *is_double = true; *indexed = true; *update = true; break;
    default: return false;
    }
    return true;
}

/* Branch to the returned placeholder when the guest page lacks `bit` in the
 * runtime page table; direct accesses must otherwise bypass slow-page
 * behavior (GCM ref register polling, raw SPU registers, null-page drops,
 * diagnostic watches). */
size_t emit_page_check(A64Builder& b, int bit)
{
    b.lsr_imm(false, 13, 9, 16);
    b.ldrb_reg(14, 22, 13);
    return b.tbz_placeholder(14, (unsigned)__builtin_ctz((unsigned)bit));
}

/* A COH page only loses ST because some line in its 64 KiB bucket has an SPU
 * reservation; most stores into the page are not on that line and can still
 * write directly. The guard falls back to the runtime store helper for a
 * reserved line, a page without WR, and when the bitmap is not published. */
struct StoreGuard {
    size_t st_missing;
    size_t skip_slow;
    size_t slow[3];
    int n;
    size_t direct;
};

static void emit_store_guard_head(A64Builder& b, StoreGuard& g)
{
    g.n = 0;
    b.lsr_imm(false, 13, 9, 16);
    b.ldrb_reg(14, 22, 13);
    g.st_missing = b.tbz_placeholder(14, 3);
    g.direct = b.pos();
}

static size_t emit_store_guard_tail(A64Builder& b, StoreGuard& g)
{
    g.skip_slow = b.b_placeholder();
    const size_t coh_pos = b.pos();
    b.patch_tbz(g.st_missing, coh_pos);
    g.slow[g.n++] = b.tbz_placeholder(14, 1);       /* WR missing */
    g.slow[g.n++] = b.tbz_placeholder(14, 2);       /* COH missing */
    b.mov_imm64(15, (uint64_t)(uintptr_t)&g_spu_coh_bits);
    b.ldr_uoff(true, 15, 15, 0);
    const size_t null_bitmap = b.cbz_placeholder(true, 15, false);
    b.lsr_imm(false, 13, 9, 10);                    /* line >> 3 */
    b.ldrb_reg(14, 15, 13);
    b.lsr_imm(false, 13, 9, 7);                     /* line */
    b.mov_imm32(15, 7);
    b.and_reg(false, 13, 13, 15);
    b.lsrv(false, 14, 14, 13);
    g.slow[g.n++] = b.tbz_placeholder(14, 0, true);  /* reserved line */
    const size_t back_direct = b.b_placeholder();
    b.patch_cbz(null_bitmap, g.direct);
    b.patch_b(back_direct, g.direct);
    return b.pos();
}

static void emit_store_guard_end(A64Builder& b, StoreGuard& g, size_t slow_pos)
{
    const size_t end = b.pos();
    b.patch_b(g.skip_slow, end);
    for (int i = 0; i < g.n; i++) b.patch_tbz(g.slow[i], slow_pos);
}

/* Store the width-sized numeric value in x2 to guest EA in x9, using the
 * direct VM path when the page permits inline stores (the runtime clears ST
 * for SPU-reserved pages, watches, null page, and raw SPU registers), or when
 * a COH page's 128-byte line is not in the reservation bitmap. */
void emit_store_value(A64Builder& b, uint32_t width)
{
    if (!fast_store_ok()) {
        b.mov_wreg(0, 9);
        b.mov_imm32(1, width);
        emit_call(b, (void*)&dcps3_jit_mem_write);
        return;
    }
    StoreGuard g;
    emit_store_guard_head(b, g);
    b.add_reg(true, 11, 21, 9);
    if (width == 1) b.mov_wreg(10, 2);
    else if (width == 2) { b.mov_wreg(10, 2); b.rev16_w(10, 10); }
    else if (width == 4) { b.mov_wreg(10, 2); b.rev_w(10, 10); }
    else { b.mov_reg(10, 2); b.rev_x(10, 10); }
    if (width == 1) b.strb_uoff(10, 11, 0);
    else if (width == 2) b.strh_uoff(10, 11, 0);
    else if (width == 4) b.str_uoff(false, 10, 11, 0);
    else b.str_uoff(true, 10, 11, 0);
    const size_t slow_pos = emit_store_guard_tail(b, g);
    b.mov_wreg(0, 9);
    b.mov_imm32(1, width);
    emit_call(b, (void*)&dcps3_jit_mem_write);
    emit_store_guard_end(b, g, slow_pos);
}

bool emit_compare(A64Builder& b, const PpuInsn& in)
{
    const bool is_imm = (in.op == PPU_OP_CMPI || in.op == PPU_OP_CMPLI);
    const bool is_unsigned = (in.op == PPU_OP_CMPL || in.op == PPU_OP_CMPLI);
    const bool is64 = in.l_bit != 0;
    b.ldr_uoff(true, 9, 19, gpr_off(in.ra));
    if (is_imm) {
        const uint64_t imm = (in.op == PPU_OP_CMPI)
            ? (uint64_t)(int64_t)in.simm
            : (uint64_t)in.imm;
        b.mov_imm64(10, imm);
    } else {
        b.ldr_uoff(true, 10, 19, gpr_off(in.rb));
    }
    b.subs_reg(is64, 31, 9, 10);
    b.cset(false, 11, is_unsigned ? 3 : 11);   /* LO or LT */
    b.cset(false, 12, is_unsigned ? 8 : 12);   /* HI or GT */
    b.lsl_imm(false, 11, 11, 3);
    b.lsl_imm(false, 12, 12, 2);
    b.orr_reg(false, 11, 11, 12);
    b.cset(false, 12, 0);                      /* EQ */
    b.lsl_imm(false, 12, 12, 1);
    b.orr_reg(false, 11, 11, 12);
    b.ldr_uoff(false, 12, 19, kXerOff);
    b.lsr_imm(false, 12, 12, 31);              /* SO */
    b.orr_reg(false, 11, 11, 12);
    const unsigned shift = (unsigned)(7 - in.bf) * 4u;
    if (shift) b.lsl_imm(false, 11, 11, shift);
    b.mov_imm32(13, ~(0xFu << shift));
    b.ldr_uoff(false, 12, 19, kCrOff);
    b.and_reg(false, 12, 12, 13);
    b.orr_reg(false, 12, 12, 11);
    b.str_uoff(false, 12, 19, kCrOff);
    return true;
}

bool emit_branch(A64Builder& b, const PpuInsn& in, uint32_t pc,
                 const LoopLabels* labels, bool* ended)
{
    if (in.op == PPU_OP_B) {
        if (in.lk) emit_store_lr(b, pc + 4);
        size_t target_pos;
        if (labels && in.target < pc && labels->find(in.target, &target_pos)) {
            emit_local_loop_branch(b, in.target, target_pos);
            *ended = true;
            return true;
        }
        emit_exit_imm(b, PPU_JIT_CONTINUE, in.target);
        *ended = true;
        return true;
    }
    if (in.op == PPU_OP_BC) {
        call_branch_cond(b, in);
        if (in.lk) emit_store_lr(b, pc + 4);
        const size_t not_taken = b.cbz_placeholder(false, 0, false);
        size_t target_pos;
        if (labels && in.target < pc && labels->find(in.target, &target_pos)) {
            emit_local_loop_branch(b, in.target, target_pos);
            b.patch_cbz(not_taken, b.pos());
            *ended = false;
            return true;
        }
        emit_exit_imm(b, PPU_JIT_CONTINUE, in.target);
        b.patch_cbz(not_taken, b.pos());
        emit_exit_imm(b, PPU_JIT_CONTINUE, pc + 4);
        *ended = true;
        return true;
    }
    if (in.op == PPU_OP_BCLR || in.op == PPU_OP_BCCTR) {
        call_branch_cond(b, in);
        if (in.lk) emit_store_lr(b, pc + 4);
        const size_t not_taken = b.cbz_placeholder(false, 0, false);
        b.ldr_uoff(false, 9, 19, in.op == PPU_OP_BCLR ? kLrOff : kCtrOff);
        b.mov_imm32(10, 0xFFFFFFFCu);
        b.and_reg(false, 9, 9, 10);
        emit_exit_reg(b, PPU_JIT_CONTINUE, 9);
        b.patch_cbz(not_taken, b.pos());
        emit_exit_imm(b, PPU_JIT_CONTINUE, pc + 4);
        *ended = true;
        return true;
    }
    return false;
}

bool emit_slow_call(A64Builder& b, const PpuInsn& in, void* fn)
{
    b.mov_reg(0, 19);
    b.mov_imm32(1, in.raw);
    emit_call(b, fn);
    return true;
}

bool emit_fp_arith(A64Builder& b, const PpuInsn& in)
{
    if (in.op == PPU_OP_FCTIWZ) {
        b.ldr_d_uoff(0, 19, fpr_off(in.rb));
        b.fcvtzs_w_d(9, 0);
        b.str_uoff(true, 9, 19, fpr_off(in.rd));
        return true;
    }
    if (in.op == PPU_OP_FCTIDZ) {
        b.ldr_d_uoff(0, 19, fpr_off(in.rb));
        b.fcvtzs_x_d(9, 0);
        b.fcmp_d(0, 0);
        b.cset(false, 10, 6);             /* VS: unordered */
        const size_t not_nan = b.cbz_placeholder(false, 10, false);
        b.movz(9, 0x8000, 48, true);      /* PPU NaN result */
        b.patch_cbz(not_nan, b.pos());
        b.str_uoff(true, 9, 19, fpr_off(in.rd));
        return true;
    }
    if (in.op == PPU_OP_FCFID) {
        b.ldr_uoff(true, 9, 19, fpr_off(in.rb));
        b.scvtf_d_x(0, 9);
        b.str_d_uoff(0, 19, fpr_off(in.rd));
        return true;
    }
    if (in.op == PPU_OP_FCMPU || in.op == PPU_OP_FCMPO) {
        b.ldr_d_uoff(0, 19, fpr_off(in.ra));
        b.ldr_d_uoff(1, 19, fpr_off(in.rb));
        b.fcmp_d(0, 1);
        b.movz(10, 0, 0, false);
        b.cset(false, 11, 6);              /* VS: unordered */
        b.orr_reg(false, 10, 10, 11);
        b.cset(false, 11, 4);              /* MI: less */
        b.lsl_imm(false, 11, 11, 3);
        b.orr_reg(false, 10, 10, 11);
        b.cset(false, 11, 12);             /* GT: greater */
        b.lsl_imm(false, 11, 11, 2);
        b.orr_reg(false, 10, 10, 11);
        b.cset(false, 11, 0);              /* EQ: equal */
        b.lsl_imm(false, 11, 11, 1);
        b.orr_reg(false, 10, 10, 11);
        const unsigned shift = (unsigned)(7 - in.bf) * 4u;
        if (shift) b.lsl_imm(false, 10, 10, shift);
        b.ldr_uoff(false, 12, 19, kCrOff);
        b.mov_imm32(13, ~(0xFu << shift));
        b.and_reg(false, 12, 12, 13);
        b.orr_reg(false, 12, 12, 10);
        b.str_uoff(false, 12, 19, kCrOff);
        return true;
    }
    bool is_single = false;
    enum Kind { NONE, ADD, SUB, MUL, DIV, SQRT, MADD, MSUB, NMADD, NMSUB,
                RSP, COPY, NEG, ABS, NABS } kind = NONE;
    switch (in.op) {
    case PPU_OP_FADD: kind = ADD; break;
    case PPU_OP_FSUB: kind = SUB; break;
    case PPU_OP_FMUL: kind = MUL; break;
    case PPU_OP_FDIV: kind = DIV; break;
    case PPU_OP_FMADD: kind = MADD; break;
    case PPU_OP_FMSUB: kind = MSUB; break;
    case PPU_OP_FNMADD: kind = NMADD; break;
    case PPU_OP_FNMSUB: kind = NMSUB; break;
    case PPU_OP_FADD_S: kind = ADD; is_single = true; break;
    case PPU_OP_FSUB_S: kind = SUB; is_single = true; break;
    case PPU_OP_FMUL_S: kind = MUL; is_single = true; break;
    case PPU_OP_FDIV_S: kind = DIV; is_single = true; break;
    case PPU_OP_FMADD_S: kind = MADD; is_single = true; break;
    case PPU_OP_FMSUB_S: kind = MSUB; is_single = true; break;
    case PPU_OP_FNMADD_S: kind = NMADD; is_single = true; break;
    case PPU_OP_FNMSUB_S: kind = NMSUB; is_single = true; break;
    case PPU_OP_FSQRT: kind = SQRT; break;
    case PPU_OP_FSQRT_S: kind = SQRT; is_single = true; break;
    case PPU_OP_FRSP: kind = RSP; break;
    case PPU_OP_FMR: kind = COPY; break;
    case PPU_OP_FNEG: kind = NEG; break;
    case PPU_OP_FABS: kind = ABS; break;
    case PPU_OP_FNABS: kind = NABS; break;
    default: return false;
    }

    if (kind == COPY) {
        b.ldr_uoff(true, 10, 19, fpr_off(in.rb));
        b.str_uoff(true, 10, 19, fpr_off(in.rd));
        return true;
    }
    if (kind == NEG || kind == ABS || kind == NABS) {
        b.ldr_uoff(true, 10, 19, fpr_off(in.rb));
        b.mov_imm64(11, kind == ABS ? 0x7FFFFFFFFFFFFFFFull : 0x8000000000000000ull);
        if (kind == NEG) b.eor_reg(true, 10, 10, 11);
        else if (kind == ABS) b.and_reg(true, 10, 10, 11);
        else b.orr_reg(true, 10, 10, 11);
        b.str_uoff(true, 10, 19, fpr_off(in.rd));
        return true;
    }
    if (kind == RSP || kind == SQRT) {
        b.ldr_d_uoff(0, 19, fpr_off(in.rb));
        if (kind == RSP) {
            b.fcvt_s_d(0, 0);
            b.fcvt_d_s(0, 0);
        } else if (is_single) {
            b.fcvt_s_d(0, 0);
            b.fsqrt_s(0, 0);
            b.fcvt_d_s(0, 0);
        } else {
            b.fsqrt_d(0, 0);
        }
        b.str_d_uoff(0, 19, fpr_off(in.rd));
        return true;
    }

    const bool is_fma = (kind == MADD || kind == MSUB || kind == NMADD || kind == NMSUB);
    const int op2 = (kind == MUL || is_fma) ? in.frc : in.rb;
    b.ldr_d_uoff(0, 19, fpr_off(in.ra));
    b.ldr_d_uoff(1, 19, fpr_off(op2));
    if (is_fma) b.ldr_d_uoff(2, 19, fpr_off(in.rb));
    if (is_single) {
        b.fcvt_s_d(0, 0);
        b.fcvt_s_d(1, 1);
        if (is_fma) b.fcvt_s_d(2, 2);
    }
    if (kind == ADD) {
        if (is_single) b.fadd_s(0, 0, 1); else b.fadd_d(0, 0, 1);
    } else if (kind == SUB) {
        if (is_single) b.fsub_s(0, 0, 1); else b.fsub_d(0, 0, 1);
    } else if (kind == MUL) {
        if (is_single) b.fmul_s(0, 0, 1); else b.fmul_d(0, 0, 1);
    } else if (kind == DIV) {
        if (is_single) b.fdiv_s(0, 0, 1); else b.fdiv_d(0, 0, 1);
    } else if (kind == MADD) {
        if (is_single) b.fmadd_s(0, 0, 1, 2); else b.fmadd_d(0, 0, 1, 2);
    } else if (kind == MSUB) {
        /* A64 FNMSUB is n*m - a; PPU FMSUB is a*c - b. */
        if (is_single) b.fnmsub_s(0, 0, 1, 2); else b.fnmsub_d(0, 0, 1, 2);
    } else if (kind == NMADD) {
        if (is_single) b.fnmadd_s(0, 0, 1, 2); else b.fnmadd_d(0, 0, 1, 2);
    } else {
        /* A64 FMSUB is a - n*m; PPU FNMSUB is -(a*c - b) = b - a*c. */
        if (is_single) b.fmsub_s(0, 0, 1, 2); else b.fmsub_d(0, 0, 1, 2);
    }
    if (is_single) b.fcvt_d_s(0, 0);
    b.str_d_uoff(0, 19, fpr_off(in.rd));
    return true;
}

uint32_t vr_off(int r) { return (uint32_t)offsetof(PpuState, vr) + (uint32_t)r * 16u; }

static void emit_vmx_load_vr(A64Builder& b, int q, int vr)
{
    b.add_imm(true, 11, 19, (uint16_t)vr_off(vr));
    b.ldr_q(q, 11, 0);
    b.neon_rev32(q, q);
}

static void emit_vmx_store_vr(A64Builder& b, int q, int vr)
{
    b.neon_rev32(q, q);
    b.add_imm(true, 11, 19, (uint16_t)vr_off(vr));
    b.str_q(q, 11, 0);
}

/* Byte-wise VMX operations (vperm/vsldoi) use guest byte order, not word
 * lanes, so they must not apply the numeric-lane rev32 conversion. */
static void emit_vmx_load_vr_raw(A64Builder& b, int q, int vr)
{
    b.add_imm(true, 11, 19, (uint16_t)vr_off(vr));
    b.ldr_q(q, 11, 0);
}

static void emit_vmx_store_vr_raw(A64Builder& b, int q, int vr)
{
    b.add_imm(true, 11, 19, (uint16_t)vr_off(vr));
    b.str_q(q, 11, 0);
}

/* Exact NEON lowering of VMX float multiply-add. The runtime slow path is
 * kept for VSCR[NJ], where denormals must be flushed on input and output. */
static bool emit_vmx_fma(A64Builder& b, const PpuInsn& in, bool nmsub)
{
    b.ldr_uoff(false, 9, 19, kVscrOff);
    const size_t nj_slow = b.tbz_placeholder(9, 16, true); /* NJ set -> slow */
    emit_vmx_load_vr(b, 0, in.ra); /* a / x */
    emit_vmx_load_vr(b, 1, in.rb); /* b / y */
    emit_vmx_load_vr(b, 2, in.frc); /* c / z */
    if (nmsub) {
        b.mov_imm32(9, 0x80000000u);
        b.neon_dup(3, 9, 2);
        b.neon_eor(1, 1, 3);
    }
    b.neon_fmla(1, 0, 2); /* y + x*z */
    if (nmsub) {
        b.neon_eor(1, 1, 3);
    }
    /* vmx_n_fix: replace a NaN result with the default quiet NaN. */
    b.mov_imm32(9, 0x7FFFFFFFu);
    b.neon_dup(4, 9, 2);
    b.neon_and(3, 1, 4);
    b.mov_imm32(9, 0x7F800000u);
    b.neon_dup(4, 9, 2);
    b.neon_cmhi(3, 3, 4, 2);
    b.mov_imm32(9, 0x7FC00000u);
    b.neon_dup(4, 9, 2);
    b.neon_and(5, 3, 4);
    b.neon_bic(1, 1, 3);
    b.neon_orr(1, 1, 5);
    emit_vmx_store_vr(b, 1, in.rd);
    const size_t skip_slow = b.b_placeholder();
    const size_t slow_pos = b.pos();
    b.patch_tbz(nj_slow, slow_pos);
    emit_slow_call(b, in, (void*)&dcps3_jit_vmx_slow);
    b.patch_b(skip_slow, b.pos());
    return true;
}

/* vaddfp/vsubfp with exact VSCR[RJ]/NaN fix-up. VSCR[NJ] uses the existing
 * slow path so denormal flush semantics stay exact. */
static bool emit_vmx_addsub(A64Builder& b, const PpuInsn& in, bool sub)
{
    b.ldr_uoff(false, 9, 19, kVscrOff);
    const size_t nj_slow = b.tbz_placeholder(9, 16, true);
    emit_vmx_load_vr(b, 0, in.ra);
    emit_vmx_load_vr(b, 1, in.rb);
    if (sub) b.neon_fsub(2, 0, 1);
    else b.neon_fadd(2, 0, 1);
    /* vmx_n_nan2(vmx_n_fix(r), a, b): A NaN, then B NaN, then fixed result. */
    b.mov_imm32(9, 0x7FFFFFFFu);
    b.neon_dup(4, 9, 2);
    b.neon_and(3, 0, 4);
    b.neon_and(6, 1, 4);
    b.mov_imm32(9, 0x7F800000u);
    b.neon_dup(5, 9, 2);
    b.neon_cmhi(3, 3, 5, 2);
    b.neon_cmhi(6, 6, 5, 2);
    b.mov_imm32(9, 0x7FC00000u);
    b.neon_dup(7, 9, 2);
    b.neon_and(8, 2, 4);
    b.neon_cmhi(8, 8, 5, 2);
    b.neon_bic(2, 2, 8);
    b.neon_and(9, 8, 7);
    b.neon_orr(2, 2, 9);
    b.neon_orr(9, 1, 7);
    b.neon_bic(2, 2, 6);
    b.neon_and(9, 9, 6);
    b.neon_orr(2, 2, 9);
    b.neon_orr(9, 0, 7);
    b.neon_bic(2, 2, 3);
    b.neon_and(9, 9, 3);
    b.neon_orr(2, 2, 9);
    emit_vmx_store_vr(b, 2, in.rd);
    const size_t skip_slow = b.b_placeholder();
    const size_t slow_pos = b.pos();
    b.patch_tbz(nj_slow, slow_pos);
    emit_slow_call(b, in, (void*)&dcps3_jit_vmx_slow);
    b.patch_b(skip_slow, b.pos());
    return true;
}

bool emit_vmx(A64Builder& b, const PpuInsn& in)
{
    const uint32_t raw = in.raw;
    const uint32_t opcd = raw >> 26;
    if (opcd == 4) {
        const uint32_t xo = raw & 0x7ffu;
        if (xo == 1156) { /* vor */
            b.add_imm(true, 11, 19, (uint16_t)vr_off(in.ra));
            b.ldr_q(0, 11, 0);
            b.add_imm(true, 12, 19, (uint16_t)vr_off(in.rb));
            b.ldr_q(1, 12, 0);
            b.neon_orr(2, 0, 1);
            b.add_imm(true, 11, 19, (uint16_t)vr_off(in.rd));
            b.str_q(2, 11, 0);
            return true;
        }
        if (xo == 652) { /* vspltw */
            b.add_imm(true, 11, 19, (uint16_t)vr_off(in.rb));
            b.ldr_uoff(false, 9, 11, (uint32_t)((in.ra & 3u) * 4u));
            b.neon_dup(0, 9, 2);
            b.add_imm(true, 11, 19, (uint16_t)vr_off(in.rd));
            b.str_q(0, 11, 0);
            return true;
        }
        if (xo == 908) { /* vspltisw */
            int imm = (int)(in.ra & 31u);
            if (imm >= 16) imm -= 32;
            uint32_t v = (uint32_t)(int32_t)imm;
            v = (v >> 24) | ((v >> 8) & 0x0000FF00u) |
                ((v << 8) & 0x00FF0000u) | (v << 24);
            b.mov_imm32(9, v);
            b.neon_dup(0, 9, 2);
            b.add_imm(true, 11, 19, (uint16_t)vr_off(in.rd));
            b.str_q(0, 11, 0);
            return true;
        }
        if ((raw & 0x3Fu) == 43u) { /* vperm */
            emit_vmx_load_vr_raw(b, 0, in.ra);
            emit_vmx_load_vr_raw(b, 1, in.rb);
            emit_vmx_load_vr_raw(b, 2, in.frc);
            b.mov_imm32(9, 0x1Fu);
            b.neon_dup(3, 9, 0);
            b.neon_and(2, 2, 3);
            b.neon_tbl2(4, 0, 2);
            emit_vmx_store_vr_raw(b, 4, in.rd);
            return true;
        }
        if ((raw & 0x3Fu) == 44u) { /* vsldoi */
            emit_vmx_load_vr_raw(b, 0, in.ra);
            emit_vmx_load_vr_raw(b, 1, in.rb);
            b.mov_imm64(12, (uint64_t)(uintptr_t)&kVmxIota[0]);
            b.ldr_q(2, 12, 0);
            b.mov_imm32(9, (uint32_t)(in.frc & 15u));
            b.neon_dup(3, 9, 0);
            b.neon_add(2, 2, 3, 0);
            b.neon_tbl2(4, 0, 2);
            emit_vmx_store_vr_raw(b, 4, in.rd);
            return true;
        }
        if (xo == 10u) return emit_vmx_addsub(b, in, false); /* vaddfp */
        if (xo == 74u) return emit_vmx_addsub(b, in, true);  /* vsubfp */
        if ((raw & 0x3Fu) == 46u) return emit_vmx_fma(b, in, false);
        if ((raw & 0x3Fu) == 47u) return emit_vmx_fma(b, in, true);
    }
    if (opcd == 31) {
        const uint32_t xo = (raw >> 1) & 0x3ffu;
        if (xo == 6) { /* lvsl */
            emit_ea(b, in, true);
            b.mov_imm32(10, 15u);
            b.and_reg(false, 9, 9, 10);
            b.mov_imm64(12, (uint64_t)(uintptr_t)&kVmxIota[0]);
            b.ldr_q(0, 12, 0);
            b.neon_dup(1, 9, 0);
            b.neon_add(0, 0, 1, 0);
            b.add_imm(true, 11, 19, (uint16_t)vr_off(in.rd));
            b.str_q(0, 11, 0);
            return true;
        }
        const bool is_load = (xo == 103 || xo == 359); /* lvx / lvxl */
        const bool is_store = (xo == 231 || xo == 487); /* stvx / stvxl */
        if ((is_load || is_store) && vm_base && (!is_store || fast_store_ok())) {
            emit_ea(b, in, true);
            b.mov_imm32(10, ~15u);
            b.and_reg(false, 9, 9, 10);
            if (is_load) {
                const size_t skip_page = emit_page_check(b, 1);
                b.add_reg(true, 11, 21, 9);
                b.ldr_q(0, 11, 0);
                b.add_imm(true, 12, 19, (uint16_t)vr_off(in.rd));
                b.str_q(0, 12, 0);
                const size_t skip_direct = b.b_placeholder();
                const size_t slow_pos = b.pos();
                b.patch_tbz(skip_page, slow_pos);
                emit_slow_call(b, in, (void*)&dcps3_jit_vmx_slow);
                b.patch_b(skip_direct, b.pos());
                return true;
            }
            StoreGuard g;
            emit_store_guard_head(b, g);
            b.add_imm(true, 12, 19, (uint16_t)vr_off(in.rd));
            b.ldr_q(0, 12, 0);
            b.add_reg(true, 11, 21, 9);
            b.str_q(0, 11, 0);
            const size_t slow_pos = emit_store_guard_tail(b, g);
            emit_slow_call(b, in, (void*)&dcps3_jit_vmx_slow);
            emit_store_guard_end(b, g, slow_pos);
            return true;
        }
        if (vm_base && (xo == 519 || xo == 775 || xo == 551 || xo == 807)) {
            const bool lvrx = (xo == 551 || xo == 807);
            emit_ea(b, in, true);
            b.mov_wreg(10, 9);
            b.mov_imm32(12, ~15u);
            b.and_reg(false, 9, 9, 12); /* aligned block */
            const size_t skip_page = emit_page_check(b, 1);
            b.mov_imm32(12, 15u);
            b.and_reg(false, 10, 10, 12); /* sh */
            b.add_reg(true, 11, 21, 9);
            b.ldr_q(1, 11, 0);
            b.mov_imm32(9, 0);
            b.neon_dup(2, 9, 2);
            b.mov_imm64(12, (uint64_t)(uintptr_t)&kVmxIota[0]);
            b.ldr_q(3, 12, 0);
            if (lvrx) b.add_imm(false, 10, 10, 0xF0u); /* sh - 16 mod 256 */
            b.neon_dup(4, 10, 0);
            b.neon_add(3, 3, 4, 0);
            b.neon_tbl2(0, 1, 3);
            b.add_imm(true, 11, 19, (uint16_t)vr_off(in.rd));
            b.str_q(0, 11, 0);
            const size_t skip_slow = b.b_placeholder();
            const size_t slow_pos = b.pos();
            b.patch_tbz(skip_page, slow_pos);
            emit_slow_call(b, in, (void*)&dcps3_jit_vmx_slow);
            b.patch_b(skip_slow, b.pos());
            return true;
        }
        if (vm_base && fast_store_ok() && (xo == 647 || xo == 903 || xo == 679 || xo == 935)) {
            const bool stvrx = (xo == 679 || xo == 935);
            emit_ea(b, in, true);
            b.mov_imm32(12, 15u);
            b.and_reg(false, 10, 9, 12);
            const size_t sh_nonzero = b.cbz_placeholder(false, 10, true);
            if (!stvrx) {
                StoreGuard g;
                emit_store_guard_head(b, g);
                b.add_imm(true, 12, 19, (uint16_t)vr_off(in.rd));
                b.ldr_q(0, 12, 0);
                b.add_reg(true, 11, 21, 9);
                b.str_q(0, 11, 0);
                const size_t slow_pos = emit_store_guard_tail(b, g);
                b.patch_cbz(sh_nonzero, slow_pos);
                emit_slow_call(b, in, (void*)&dcps3_jit_vmx_slow);
                emit_store_guard_end(b, g, slow_pos);
            } else {
                const size_t skip_slow = b.b_placeholder();
                const size_t slow_pos = b.pos();
                b.patch_cbz(sh_nonzero, slow_pos);
                emit_slow_call(b, in, (void*)&dcps3_jit_vmx_slow);
                b.patch_b(skip_slow, b.pos());
            }
            return true;
        }
    }
    return emit_slow_call(b, in, (void*)&dcps3_jit_vmx_slow);
}

bool emit_insn(A64Builder& b, const PpuInsn& in, uint32_t pc, bool* ended,
                const LoopLabels* labels)
{
    *ended = false;
    if (emit_fp_arith(b, in)) return true;
    switch (in.op) {
    case PPU_OP_SYNC:
        b.dmb_ish();
        return true;
    case PPU_OP_VMX:
        return emit_vmx(b, in);
    case PPU_OP_ISYNC:
    case PPU_OP_DCBT:
    case PPU_OP_DCBTST:
    case PPU_OP_DCBA:
    case PPU_OP_DCBF:
    case PPU_OP_DCBST:
    case PPU_OP_ICBI:
        return true;
    case PPU_OP_DCBZ:
        /* dc bz is rare; let the interpreter perform the 128-byte clear. */
        return false;
    case PPU_OP_B:
    case PPU_OP_BC:
    case PPU_OP_BCLR:
    case PPU_OP_BCCTR: {
        bool branch_ended = true;
        const bool ok = emit_branch(b, in, pc, labels, &branch_ended);
        *ended = branch_ended;
        return ok;
    }
    case PPU_OP_SC:
        emit_exit_imm(b, PPU_JIT_SYSCALL, pc);
        *ended = true;
        return true;
    case PPU_OP_ADDI: {
        load_gpr_or_zero(b, 9, in.ra);
        b.mov_imm64(10, (uint64_t)(int64_t)in.simm);
        b.add_reg(true, 9, 9, 10);
        store_gpr(b, 9, in.rd);
        return true;
    }
    case PPU_OP_ADDIS: {
        load_gpr_or_zero(b, 9, in.ra);
        const uint64_t imm = (uint64_t)(int64_t)(int32_t)((uint32_t)in.simm << 16);
        b.mov_imm64(10, imm);
        b.add_reg(true, 9, 9, 10);
        store_gpr(b, 9, in.rd);
        return true;
    }
    case PPU_OP_ADD:
        b.ldr_uoff(true, 9, 19, gpr_off(in.ra));
        b.ldr_uoff(true, 10, 19, gpr_off(in.rb));
        b.add_reg(true, 9, 9, 10);
        store_gpr(b, 9, in.rd);
        return true;
    case PPU_OP_SUBF:
        b.ldr_uoff(true, 9, 19, gpr_off(in.rb));
        b.ldr_uoff(true, 10, 19, gpr_off(in.ra));
        b.sub_reg(true, 9, 9, 10);
        store_gpr(b, 9, in.rd);
        return true;
    case PPU_OP_NEG:
        b.ldr_uoff(true, 10, 19, gpr_off(in.ra));
        b.movz(9, 0, 0, true);
        b.sub_reg(true, 9, 9, 10);
        store_gpr(b, 9, in.rd);
        return true;
    case PPU_OP_SLW:
    case PPU_OP_SRW:
    case PPU_OP_SLD:
    case PPU_OP_SRD: {
        const bool is64 = (in.op == PPU_OP_SLD || in.op == PPU_OP_SRD);
        const bool left = (in.op == PPU_OP_SLW || in.op == PPU_OP_SLD);
        b.ldr_uoff(true, 9, 19, gpr_off(in.rd));
        b.ldr_uoff(true, 10, 19, gpr_off(in.rb));
        b.movz(12, is64 ? 0x40u : 0x20u, 0, is64);
        b.and_reg(is64, 11, 10, 12);
        const size_t count_ok = b.cbz_placeholder(is64, 11);
        b.movz(9, 0, 0, true);
        const size_t done = b.b_placeholder();
        const size_t normal = b.pos();
        b.patch_cbz(count_ok, normal);
        if (left) b.lslv(is64, 9, 9, 10);
        else b.lsrv(is64, 9, 9, 10);
        b.patch_b(done, b.pos());
        store_gpr(b, 9, in.ra);
        return true;
    }
    case PPU_OP_SRAWI: {
        b.ldr_uoff(true, 9, 19, gpr_off(in.rd));
        const unsigned sh = in.sh & 31u;
        b.mov_imm32(10, sh);
        if (sh != 0) {
            b.lsl_imm(false, 11, 9, 32u - sh);
            b.subs_reg(false, 13, 11, 31);
            b.cset(false, 14, 1);          /* low bits shifted out nonzero */
            b.lsr_imm(false, 12, 9, 31);   /* source sign */
            b.and_reg(false, 12, 12, 14);
        } else {
            b.movz(12, 0, 0, false);
        }
        b.asrv(false, 9, 9, 10);
        b.sxtw(9, 9);
        store_gpr(b, 9, in.ra);
        emit_set_ca_w12(b);
        return true;
    }
    case PPU_OP_MULLI:
        b.ldr_uoff(true, 9, 19, gpr_off(in.ra));
        b.mov_imm64(10, (uint64_t)(int64_t)in.simm);
        b.mul(true, 9, 9, 10);
        store_gpr(b, 9, in.rd);
        return true;
    case PPU_OP_MULLW:
        b.ldr_uoff(false, 9, 19, gpr_off(in.ra));
        b.ldr_uoff(false, 10, 19, gpr_off(in.rb));
        b.mul(false, 9, 9, 10);
        b.sxtw(9, 9);
        store_gpr(b, 9, in.rd);
        return true;
    case PPU_OP_MULLD:
        b.ldr_uoff(true, 9, 19, gpr_off(in.ra));
        b.ldr_uoff(true, 10, 19, gpr_off(in.rb));
        b.mul(true, 9, 9, 10);
        store_gpr(b, 9, in.rd);
        return true;
    case PPU_OP_AND:
        b.ldr_uoff(true, 9, 19, gpr_off(in.rd));
        b.ldr_uoff(true, 10, 19, gpr_off(in.rb));
        b.and_reg(true, 9, 9, 10);
        store_gpr(b, 9, in.ra);
        return true;
    case PPU_OP_OR:
        b.ldr_uoff(true, 9, 19, gpr_off(in.rd));
        b.ldr_uoff(true, 10, 19, gpr_off(in.rb));
        b.orr_reg(true, 9, 9, 10);
        store_gpr(b, 9, in.ra);
        return true;
    case PPU_OP_XOR:
        b.ldr_uoff(true, 9, 19, gpr_off(in.rd));
        b.ldr_uoff(true, 10, 19, gpr_off(in.rb));
        b.eor_reg(true, 9, 9, 10);
        store_gpr(b, 9, in.ra);
        return true;
    case PPU_OP_NOR:
        b.ldr_uoff(true, 9, 19, gpr_off(in.rd));
        b.ldr_uoff(true, 10, 19, gpr_off(in.rb));
        b.orr_reg(true, 9, 9, 10);
        b.movn(11, 0, 0, true);
        b.eor_reg(true, 9, 9, 11);
        store_gpr(b, 9, in.ra);
        return true;
    case PPU_OP_ORI:
        b.ldr_uoff(true, 9, 19, gpr_off(in.rd));
        b.mov_imm64(10, (uint64_t)in.imm);
        b.orr_reg(true, 9, 9, 10);
        store_gpr(b, 9, in.ra);
        return true;
    case PPU_OP_ORIS:
        b.ldr_uoff(true, 9, 19, gpr_off(in.rd));
        b.mov_imm64(10, (uint64_t)in.imm << 16);
        b.orr_reg(true, 9, 9, 10);
        store_gpr(b, 9, in.ra);
        return true;
    case PPU_OP_XORI:
        b.ldr_uoff(true, 9, 19, gpr_off(in.rd));
        b.mov_imm64(10, (uint64_t)in.imm);
        b.eor_reg(true, 9, 9, 10);
        store_gpr(b, 9, in.ra);
        return true;
    case PPU_OP_XORIS:
        b.ldr_uoff(true, 9, 19, gpr_off(in.rd));
        b.mov_imm64(10, (uint64_t)in.imm << 16);
        b.eor_reg(true, 9, 9, 10);
        store_gpr(b, 9, in.ra);
        return true;
    case PPU_OP_ANDI_DOT:
    case PPU_OP_ANDIS_DOT: {
        b.ldr_uoff(true, 9, 19, gpr_off(in.rd));
        const uint64_t imm = (in.op == PPU_OP_ANDI_DOT)
            ? (uint64_t)in.imm : ((uint64_t)in.imm << 16);
        b.mov_imm64(10, imm);
        b.and_reg(true, 9, 9, 10);
        store_gpr(b, 9, in.ra);
        emit_set_cr0_x9(b);
        return true;
    }
    case PPU_OP_EXTSB:
        b.ldr_uoff(false, 9, 19, gpr_off(in.rd));
        b.sxtb(10, 9);
        store_gpr(b, 10, in.ra);
        return true;
    case PPU_OP_EXTSH:
        b.ldr_uoff(false, 9, 19, gpr_off(in.rd));
        b.sxth(10, 9);
        store_gpr(b, 10, in.ra);
        return true;
    case PPU_OP_EXTSW:
        b.ldr_uoff(false, 9, 19, gpr_off(in.rd));
        b.sxtw(10, 9);
        store_gpr(b, 10, in.ra);
        return true;
    case PPU_OP_CMP:
    case PPU_OP_CMPL:
    case PPU_OP_CMPI:
    case PPU_OP_CMPLI:
        return emit_compare(b, in);
    case PPU_OP_MFSPR: {
        switch (in.spr) {
        case 1: b.ldr_uoff(false, 9, 19, kXerOff); break;
        case 8: b.ldr_uoff(true, 9, 19, kLrOff); break;
        case 9: b.ldr_uoff(true, 9, 19, kCtrOff); break;
        case 256: b.ldr_uoff(false, 9, 19, kVrsaveOff); break;
        case 287: b.mov_imm32(9, 0x00710000u); break;
        default: b.movz(9, 0, 0, true); break;
        }
        store_gpr(b, 9, in.rd);
        return true;
    }
    case PPU_OP_MTSPR:
        b.ldr_uoff(true, 9, 19, gpr_off(in.rd));
        switch (in.spr) {
        case 1: b.str_uoff(false, 9, 19, kXerOff); break;
        case 8: b.str_uoff(true, 9, 19, kLrOff); break;
        case 9: b.str_uoff(true, 9, 19, kCtrOff); break;
        case 256: b.str_uoff(false, 9, 19, kVrsaveOff); break;
        default: break;
        }
        return true;
    case PPU_OP_MFCR:
        b.ldr_uoff(false, 9, 19, kCrOff);
        store_gpr(b, 9, in.rd);
        return true;
    case PPU_OP_ADDIC:
    case PPU_OP_ADDIC_DOT: {
        b.ldr_uoff(true, 9, 19, gpr_off(in.ra));
        b.mov_imm64(10, (uint64_t)(int64_t)in.simm);
        b.adds_reg(true, 9, 9, 10);
        b.cset(false, 12, 2);             /* CS/HS: unsigned carry */
        emit_set_ca_w12(b);
        store_gpr(b, 9, in.rd);
        if (in.op == PPU_OP_ADDIC_DOT) emit_set_cr0_x9(b);
        return true;
    }
    case PPU_OP_ADDC: {
        b.ldr_uoff(true, 9, 19, gpr_off(in.ra));
        b.ldr_uoff(true, 10, 19, gpr_off(in.rb));
        b.adds_reg(true, 9, 9, 10);
        b.cset(false, 12, 2);
        emit_set_ca_w12(b);
        store_gpr(b, 9, in.rd);
        return true;
    }
    case PPU_OP_SUBFIC: {
        b.ldr_uoff(true, 9, 19, gpr_off(in.ra));
        b.mov_imm64(10, (uint64_t)(int64_t)in.simm);
        b.subs_reg(true, 9, 10, 9);
        b.cset(false, 12, 2);
        emit_set_ca_w12(b);
        store_gpr(b, 9, in.rd);
        return true;
    }
    case PPU_OP_SUBFC: {
        b.ldr_uoff(true, 9, 19, gpr_off(in.rb));
        b.ldr_uoff(true, 10, 19, gpr_off(in.ra));
        b.subs_reg(true, 9, 9, 10);
        b.cset(false, 12, 2);              /* CS/HS: no borrow */
        emit_set_ca_w12(b);
        store_gpr(b, 9, in.rd);
        return true;
    }
    case PPU_OP_ADDZE: {
        b.ldr_uoff(true, 9, 19, gpr_off(in.ra));
        b.ldr_uoff(false, 10, 19, kXerOff);
        b.lsr_imm(false, 10, 10, 29);
        b.movz(11, 1, 0, false);
        b.and_reg(false, 10, 10, 11);
        b.adds_reg(true, 9, 9, 10);
        b.cset(false, 12, 2);
        emit_set_ca_w12(b);
        store_gpr(b, 9, in.rd);
        return true;
    }
    case PPU_OP_MULHW: {
        b.ldr_uoff(false, 9, 19, gpr_off(in.ra));
        b.ldr_uoff(false, 10, 19, gpr_off(in.rb));
        b.smull(9, 9, 10);
        b.mov_imm32(11, 32);
        b.asrv(true, 9, 9, 11);
        store_gpr(b, 9, in.rd);
        return true;
    }
    case PPU_OP_MULHWU: {
        b.ldr_uoff(false, 9, 19, gpr_off(in.ra));
        b.ldr_uoff(false, 10, 19, gpr_off(in.rb));
        b.umull(9, 9, 10);
        b.lsr_imm(true, 9, 9, 32);
        store_gpr(b, 9, in.rd);
        return true;
    }
    case PPU_OP_CROR:
    case PPU_OP_CRORC:
    case PPU_OP_CRNOR:
    case PPU_OP_CRNAND: {
        b.ldr_uoff(false, 9, 19, kCrOff);
        const unsigned sha = 31u - (in.cr_ba & 31u);
        const unsigned shb = 31u - (in.cr_bb & 31u);
        if (sha) b.lsr_imm(false, 10, 9, sha); else b.mov_wreg(10, 9);
        b.movz(11, 1, 0, false);
        b.and_reg(false, 10, 10, 11);
        if (shb) b.lsr_imm(false, 12, 9, shb); else b.mov_wreg(12, 9);
        b.and_reg(false, 12, 12, 11);
        if (in.op == PPU_OP_CRORC) b.eor_reg(false, 12, 12, 11);
        if (in.op == PPU_OP_CRNAND) {
            b.and_reg(false, 10, 10, 12);
            b.eor_reg(false, 10, 10, 11);
        } else {
            b.orr_reg(false, 10, 10, 12);
            if (in.op == PPU_OP_CRNOR) b.eor_reg(false, 10, 10, 11);
        }
        const unsigned sht = 31u - (in.cr_bt & 31u);
        b.mov_imm32(13, ~(1u << sht));
        b.and_reg(false, 9, 9, 13);
        if (sht) b.lsl_imm(false, 10, 10, sht);
        b.orr_reg(false, 9, 9, 10);
        b.str_uoff(false, 9, 19, kCrOff);
        return true;
    }
    case PPU_OP_CNTLZW:
        b.ldr_uoff(false, 9, 19, gpr_off(in.rd));
        b.clz_w(9, 9);
        store_gpr(b, 9, in.ra);
        return true;
    case PPU_OP_CNTLZD:
        b.ldr_uoff(true, 9, 19, gpr_off(in.rd));
        b.clz_x(9, 9);
        store_gpr(b, 9, in.ra);
        return true;
    case PPU_OP_RLDICL:
    case PPU_OP_RLDICR:
    case PPU_OP_RLDIC: {
        b.ldr_uoff(true, 9, 19, gpr_off(in.rd));
        emit_rotl64_reg_imm(b, 9, in.sh);
        uint64_t mask;
        if (in.op == PPU_OP_RLDICL) mask = mask64(in.mb, 63);
        else if (in.op == PPU_OP_RLDICR) mask = mask64(0, in.mb);
        else mask = mask64(in.mb, 63 - in.sh);
        if (mask != ~0ull) {
            b.mov_imm64(10, mask);
            b.and_reg(true, 9, 9, 10);
        }
        store_gpr(b, 9, in.ra);
        return true;
    }
    case PPU_OP_RLDIMI: {
        const uint64_t mask = mask64(in.mb, 63 - in.sh);
        b.ldr_uoff(true, 9, 19, gpr_off(in.rd));
        emit_rotl64_reg_imm(b, 9, in.sh);
        if (mask != ~0ull) {
            b.mov_imm64(10, mask);
            b.and_reg(true, 9, 9, 10);
        }
        b.ldr_uoff(true, 11, 19, gpr_off(in.ra));
        if (mask != 0) {
            b.mov_imm64(10, ~mask);
            b.and_reg(true, 11, 11, 10);
        }
        b.orr_reg(true, 9, 9, 11);
        store_gpr(b, 9, in.ra);
        return true;
    }
    case PPU_OP_RLWINM:
    case PPU_OP_RLWIMI: {
        const uint64_t mask = rlw_mask_word(in.mb, in.me);
        b.ldr_uoff(false, 9, 19, gpr_off(in.rd));
        b.ror_imm(false, 9, 9, (32u - (in.sh & 31u)) & 31u);
        b.lsl_imm(true, 10, 9, 32);
        b.orr_reg(true, 9, 9, 10);
        if (mask != ~0ull) {
            b.mov_imm64(10, mask);
            b.and_reg(true, 9, 9, 10);
        }
        if (in.op == PPU_OP_RLWIMI) {
            b.ldr_uoff(true, 11, 19, gpr_off(in.ra));
            if (mask != 0) {
                b.mov_imm64(10, ~mask);
                b.and_reg(true, 11, 11, 10);
            }
            b.orr_reg(true, 9, 9, 11);
        }
        store_gpr(b, 9, in.ra);
        return true;
    }
    case PPU_OP_MTCRF:
        b.mov_reg(0, 19);
        b.mov_imm32(1, in.crm);
        b.ldr_uoff(false, 2, 19, gpr_off(in.rd));
        emit_call(b, (void*)&dcps3_jit_mtcrf);
        return true;
    case PPU_OP_MCRF:
    case PPU_OP_CRAND:
    case PPU_OP_CRXOR:
    case PPU_OP_CREQV:
    case PPU_OP_CRANDC:
    case PPU_OP_LWARX:
    case PPU_OP_LDARX:
    case PPU_OP_STWCX:
    case PPU_OP_STDCX:
    case PPU_OP_ADDE:
    case PPU_OP_ADDME:
    case PPU_OP_SUBFE:
    case PPU_OP_SUBFME:
    case PPU_OP_SUBFZE:
    case PPU_OP_MULHD:
    case PPU_OP_MULHDU:
    case PPU_OP_DIVW:
    case PPU_OP_DIVWU:
    case PPU_OP_DIVD:
    case PPU_OP_DIVDU:
    case PPU_OP_NAND:
    case PPU_OP_EQV:
    case PPU_OP_ANDC:
    case PPU_OP_ORC:
    case PPU_OP_SRAW:
    case PPU_OP_SRAD:
    case PPU_OP_SRADI:
    case PPU_OP_RLWNM:
    case PPU_OP_RLDCL:
    case PPU_OP_RLDCR:
        return emit_slow_call(b, in, (void*)&dcps3_jit_int_slow);
    case PPU_OP_STFIWX:
    case PPU_OP_FADD:
    case PPU_OP_FSUB:
    case PPU_OP_FMUL:
    case PPU_OP_FDIV:
    case PPU_OP_FMADD:
    case PPU_OP_FMSUB:
    case PPU_OP_FNMADD:
    case PPU_OP_FNMSUB:
    case PPU_OP_FADD_S:
    case PPU_OP_FSUB_S:
    case PPU_OP_FMUL_S:
    case PPU_OP_FDIV_S:
    case PPU_OP_FMADD_S:
    case PPU_OP_FMSUB_S:
    case PPU_OP_FNMADD_S:
    case PPU_OP_FNMSUB_S:
    case PPU_OP_FSQRT:
    case PPU_OP_FSQRT_S:
    case PPU_OP_FRSP:
    case PPU_OP_FMR:
    case PPU_OP_FNEG:
    case PPU_OP_FABS:
    case PPU_OP_FNABS:
    case PPU_OP_FCTIW:
    case PPU_OP_FCTIWZ:
    case PPU_OP_FCTID:
    case PPU_OP_FCFID:
    case PPU_OP_FCMPU:
    case PPU_OP_FCMPO:
    case PPU_OP_FSEL:
        return emit_slow_call(b, in, (void*)&dcps3_jit_fp_slow);
    default:
        break;
    }

    bool load = false, sign = false, indexed = false, update = false;
    uint32_t width = 0;
    bool fp_load = false, fp_indexed = false, fp_update = false, fp_double = false;
    uint32_t fp_width = 4;
    if (fp_mem_shape(in.op, &fp_load, &fp_width, &fp_indexed, &fp_update, &fp_double)) {
        emit_ea(b, in, fp_indexed);
        if (vm_base) {
            if (fp_load) {
                const size_t skip_page = emit_page_check(b, 1);
                b.add_reg(true, 11, 21, 9);
                if (fp_double) {
                    b.ldr_uoff(true, 10, 11, 0);
                    b.rev_x(10, 10);
                    b.str_uoff(true, 10, 19, fpr_off(in.rd));
                } else {
                    b.ldr_uoff(false, 10, 11, 0);
                    b.rev_w(10, 10);
                    b.fmov_s_w(0, 10);
                    b.fcvt_d_s(0, 0);
                    b.str_d_uoff(0, 19, fpr_off(in.rd));
                }
                if (fp_update && in.ra) b.str_uoff(true, 20, 19, gpr_off(in.ra));
                const size_t skip_direct = b.b_placeholder();
                const size_t slow_pos = b.pos();
                b.patch_tbz(skip_page, slow_pos);
                emit_slow_call(b, in, (void*)&dcps3_jit_fp_slow);
                b.patch_b(skip_direct, b.pos());
                return true;
            }
            if (fp_double) {
                b.ldr_uoff(true, 2, 19, fpr_off(in.rd));
            } else {
                b.ldr_d_uoff(0, 19, fpr_off(in.rd));
                b.fcvt_s_d(0, 0);
                b.fmov_w_s(10, 0);
                b.mov_wreg(2, 10);
            }
            emit_store_value(b, fp_width);
            if (fp_update && in.ra) b.str_uoff(true, 20, 19, gpr_off(in.ra));
            return true;
        }
        return emit_slow_call(b, in, (void*)&dcps3_jit_fp_slow);
    }
    if (mem_shape(in.op, &load, &width, &sign, &indexed, &update)) {
        emit_ea(b, in, indexed);
        if (load && vm_base) {
            /* Direct big-endian guest load: x21 is the guest VM base. */
            const size_t skip_page = emit_page_check(b, 1);
            b.add_reg(true, 11, 21, 9);
            if (width == 1) {
                b.ldrb_uoff(10, 11, 0);
                if (sign) b.sxtb(10, 10);
            } else if (width == 2) {
                b.ldrh_uoff(10, 11, 0);
                b.rev16_w(10, 10);
                if (sign) b.sxth(10, 10);
            } else if (width == 4) {
                b.ldr_uoff(false, 10, 11, 0);
                b.rev_w(10, 10);
                if (sign) b.sxtw(10, 10);
            } else {
                b.ldr_uoff(true, 10, 11, 0);
                b.rev_x(10, 10);
            }
            store_gpr(b, 10, in.rd);
            const size_t skip_direct = b.b_placeholder();
            const size_t slow_pos = b.pos();
            b.patch_tbz(skip_page, slow_pos);
            b.mov_wreg(0, 9);
            b.mov_imm32(1, width);
            b.mov_imm32(2, sign ? 1u : 0u);
            emit_call(b, (void*)&dcps3_jit_mem_read);
            store_gpr(b, 0, in.rd);
            b.patch_b(skip_direct, b.pos());
        } else if (load) {
            b.mov_wreg(0, 9);
            b.mov_imm32(1, width);
            b.mov_imm32(2, sign ? 1u : 0u);
            emit_call(b, (void*)&dcps3_jit_mem_read);
            store_gpr(b, 0, in.rd);
        } else {
            b.ldr_uoff(true, 2, 19, gpr_off(in.rd));
            emit_store_value(b, width);
        }
        if (update && in.ra != 0) {
            b.str_uoff(true, 20, 19, gpr_off(in.ra));
        }
        return true;
    }
    return false;
}

bool compile_impl(uint32_t start_pc, PpuJitFetchFn fetch, void* user,
                  PpuJitBlock* out, char* err, size_t err_size)
{
    if (!fetch || !out) return false;
    A64Builder b;
    emit_prologue(b);
    const size_t chain_body_pos = b.pos();
    uint32_t pc = start_pc;
    uint32_t count = 0;
    bool ended = false;
    LoopLabels labels;
    for (; count < 64; ++count) {
        uint32_t raw = 0;
        if (!fetch(user, pc, &raw)) {
            if (count == 0) {
                if (err && err_size) snprintf(err, err_size, "fetch failed at 0x%08X", pc);
                return false;
            }
            emit_exit_imm(b, PPU_JIT_CONTINUE, pc);
            ended = true;
            break;
        }
        PpuInsn in;
        ppu_decode(raw, pc, &in);
        labels.add(pc, b.pos());
        if (in.op == PPU_OP_UNKNOWN || !emit_insn(b, in, pc, &ended, &labels)) {
            emit_exit_imm(b, PPU_JIT_UNSUPPORTED, pc);
            ended = true;
            break;
        }
        if (ended) {
            count++;
            break;
        }
        pc += 4;
    }
    if (!ended) emit_exit_imm(b, PPU_JIT_CONTINUE, pc);

    const size_t bytes = b.words.size() * sizeof(uint32_t);
    void* rw = nullptr;
    void* rx = nullptr;
    if (!dcps3_jit_code_claim(bytes, &rw, &rx)) {
        if (err && err_size) snprintf(err, err_size, "no executable code memory");
        return false;
    }
    memcpy(rw, b.words.data(), bytes);
    dcps3_jit_code_commit(rx, bytes);
    out->start_pc = start_pc;
    out->insn_count = count + (ended ? 0 : 1);
    out->code_size = (uint32_t)bytes;
    out->fn = (uint32_t (*)(PpuState*))rx;
    out->chain_fn = jit_chain_enabled()
        ? (uint32_t (*)(PpuState*))((uint8_t*)rx + chain_body_pos * sizeof(uint32_t))
        : nullptr;
    return true;
}

bool selftest_fetch(void* user, uint32_t pc, uint32_t* out)
{
    const uint32_t* base = (const uint32_t*)user;
    if (pc < 0x1000u || ((pc - 0x1000u) & 3u)) return false;
    const uint32_t idx = (pc - 0x1000u) / 4u;
    if (idx >= 8) return false;
    *out = base[idx];
    return true;
}

} // namespace

extern "C" bool dcps3_ppu_jit_supported(void)
{
#if defined(__aarch64__) && (defined(__ANDROID__) || defined(__linux__))
    return true;
#else
    return false;
#endif
}

extern "C" bool dcps3_ppu_jit_enabled(void)
{
    /* Runtime JIT is the default PPU path; DCP3_PPU_JIT=0 is the developer
     * escape hatch for interpreter-only runs. */
    const char* e = getenv("DCP3_PPU_JIT");
    return !(e && *e && strcmp(e, "0") == 0);
}

extern "C" bool dcps3_ppu_jit_compile_block(uint32_t start_pc, PpuJitFetchFn fetch,
                                             void* user, PpuJitBlock* out,
                                             char* err, size_t err_size)
{
    if (err && err_size) err[0] = '\0';
    *out = PpuJitBlock();
    if (!dcps3_jit_code_available()) {
        if (err && err_size) snprintf(err, err_size, "memfd executable memory unavailable");
        return false;
    }
    return compile_impl(start_pc, fetch, user, out, err, err_size);
}

extern "C" bool dcps3_ppu_jit_selftest(char* err, size_t err_size)
{
    if (err && err_size) err[0] = '\0';
    /* addi r3,0,5; addi r4,0,7; add r5,r3,r4; addi r6,0,3;
     * mullw r7,r5,r6; blr */
    static const uint32_t code[6] = {
        0x38600005u, 0x38800007u, 0x7CA32214u,
        0x38C00003u, 0x7CE531D6u, 0x4E800020u,
    };
    if (!dcps3_ppu_jit_supported()) {
        /* Host build: still compile the block to catch emitter/build errors;
         * do not execute AArch64 bytes on the host. */
        PpuJitBlock blk;
        if (!compile_impl(0x1000u, selftest_fetch, (void*)code, &blk, err, err_size))
            return false;
        return true;
    }
    PpuJitBlock blk;
    if (!compile_impl(0x1000u, selftest_fetch, (void*)code, &blk, err, err_size))
        return false;
    PpuState st{};
    const uint32_t status = blk.fn(&st);
    if (status != PPU_JIT_CONTINUE || (uint32_t)st.cia != 0u || st.gpr[7] != 36u) {
        if (err && err_size)
            snprintf(err, err_size, "status=%u next=0x%X gpr7=%llu",
                     status, (uint32_t)st.cia, (unsigned long long)st.gpr[7]);
        return false;
    }
    return true;
}
