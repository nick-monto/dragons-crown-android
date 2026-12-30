#include "ppu_interp.h"
#include "ppu_vmx_exec.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>

extern "C" void dcps3_ppu_reservation_open(PpuState*, uint32_t, uint64_t)
    __attribute__((weak));
extern "C" int dcps3_ppu_store_conditional32(PpuState*, uint32_t, uint32_t, uint32_t)
    __attribute__((weak));
extern "C" int dcps3_ppu_store_conditional64(PpuState*, uint32_t, uint64_t, uint64_t)
    __attribute__((weak));

namespace {

constexpr uint32_t kXerCa = 1u << 29;
constexpr uint32_t kXerSo = 1u << 31;

inline uint16_t be16(const uint8_t* p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }
inline uint32_t be32(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}
inline uint64_t be64(const uint8_t* p) { return ((uint64_t)be32(p) << 32) | be32(p + 4); }
inline void put16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
inline void put32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
inline void put64(uint8_t* p, uint64_t v) { put32(p, (uint32_t)(v >> 32)); put32(p + 4, (uint32_t)v); }

bool mr(const PpuMemory* m, uint32_t ea, void* out, size_t n)
{
    return m && m->read && m->read(m->user, ea, out, n);
}
bool mw(const PpuMemory* m, uint32_t ea, const void* in, size_t n)
{
    return m && m->write && m->write(m->user, ea, in, n);
}

bool read16(const PpuMemory* m, uint32_t ea, uint16_t* out)
{
    uint8_t b[2];
    if (!mr(m, ea, b, 2)) return false;
    *out = be16(b);
    return true;
}
bool read32(const PpuMemory* m, uint32_t ea, uint32_t* out)
{
    uint8_t b[4];
    if (!mr(m, ea, b, 4)) return false;
    *out = be32(b);
    return true;
}
bool read64(const PpuMemory* m, uint32_t ea, uint64_t* out)
{
    uint8_t b[8];
    if (!mr(m, ea, b, 8)) return false;
    *out = be64(b);
    return true;
}
bool write16(const PpuMemory* m, uint32_t ea, uint16_t v)
{
    uint8_t b[2]; put16(b, v); return mw(m, ea, b, 2);
}
bool write32(const PpuMemory* m, uint32_t ea, uint32_t v)
{
    uint8_t b[4]; put32(b, v); return mw(m, ea, b, 4);
}
bool write64(const PpuMemory* m, uint32_t ea, uint64_t v)
{
    uint8_t b[8]; put64(b, v); return mw(m, ea, b, 8);
}
uint32_t cr_shift(int bf) { return (uint32_t)((7 - bf) * 4); }
uint32_t cr_get_field(const PpuState* s, int bf)
{
    return (s->cr >> cr_shift(bf)) & 0xfu;
}
void cr_set_field(PpuState* s, int bf, uint32_t v)
{
    uint32_t sh = cr_shift(bf);
    s->cr = (s->cr & ~(0xfu << sh)) | ((v & 0xfu) << sh);
}
int cr_bit(const PpuState* s, int bt) { return (int)((s->cr >> (31 - bt)) & 1u); }
void cr_set_bit(PpuState* s, int bt, int v)
{
    uint32_t m = 1u << (31 - bt);
    s->cr = (s->cr & ~m) | (v ? m : 0u);
}
uint32_t xer_ca(const PpuState* s) { return (s->xer >> 29) & 1u; }
void xer_set_ca(PpuState* s, uint32_t ca)
{
    s->xer = (s->xer & ~kXerCa) | (ca ? kXerCa : 0u);
}
uint32_t xer_so(const PpuState* s) { return (s->xer & kXerSo) ? 1u : 0u; }

void set_cr0_value(PpuState* s, int64_t v)
{
    uint32_t c = (v < 0) ? 8u : (v > 0) ? 4u : 2u;
    cr_set_field(s, 0, c | xer_so(s));
}
void set_cr_compare(PpuState* s, int bf, int64_t a, int64_t b)
{
    uint32_t c = (a < b) ? 8u : (a > b) ? 4u : 2u;
    cr_set_field(s, bf, c | xer_so(s));
}
void set_cr_compare_u(PpuState* s, int bf, uint64_t a, uint64_t b)
{
    uint32_t c = (a < b) ? 8u : (a > b) ? 4u : 2u;
    cr_set_field(s, bf, c | xer_so(s));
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
int64_t sraw(uint32_t* xer, int32_t rs, int n)
{
    int sh = n & 0x3f;
    uint32_t so = (sh == 0) ? 0u : (sh >= 32) ? (uint32_t)rs
                  : ((uint32_t)rs & ((1u << sh) - 1u));
    *xer = (*xer & ~kXerCa) | ((rs < 0 && so != 0u) ? kXerCa : 0u);
    return (int64_t)((sh >= 32) ? (rs >> 31) : (rs >> sh));
}
int64_t srad(uint32_t* xer, int64_t rs, int n)
{
    int sh = n & 0x7f;
    uint64_t so = (sh == 0) ? 0ull : (sh >= 64) ? (uint64_t)rs
                   : ((uint64_t)rs & ((1ull << sh) - 1ull));
    *xer = (*xer & ~kXerCa) | ((rs < 0 && so != 0ull) ? kXerCa : 0u);
    return (sh >= 64) ? (rs >> 63) : (rs >> sh);
}

bool branch_condition(PpuState* s, const PpuInsn& in)
{
    bool ctr_ok = true, cond_ok = true;
    if (!(in.bo & 0x04)) {
        s->ctr = s->ctr - 1;
        ctr_ok = (in.bo & 0x02) ? (s->ctr == 0) : (s->ctr != 0);
    }
    if (!(in.bo & 0x10)) {
        int bit = cr_bit(s, in.bi & 31);
        cond_ok = bit == ((in.bo & 0x08) ? 1 : 0);
    }
    return ctr_ok && cond_ok;
}

uint32_t ea_indexed(const PpuState* s, const PpuInsn& in)
{
    return (uint32_t)((in.ra ? s->gpr[in.ra] : 0) + s->gpr[in.rb]);
}
uint32_t ea_disp(const PpuState* s, const PpuInsn& in)
{
    return (uint32_t)((in.ra ? s->gpr[in.ra] : 0) + (int64_t)in.simm);
}

} // namespace

void ppu_interp_run(PpuState* s, const PpuMemory* mem, uint32_t start_pc,
                    uint32_t return_lr, uint64_t max_steps, PpuStop* stop)
{
    if (!stop) return;
    *stop = PpuStop();
    stop->reason = PPU_STOP_STEP_LIMIT;
    if (!s || !mem || !mem->read || !mem->write) {
        stop->reason = PPU_STOP_FAULT;
        return;
    }
    uint32_t pc = start_pc;
    for (uint64_t steps = 0; steps < max_steps; steps++) {
        s->cia = pc;
        if (mem->special) {
            uint32_t next_pc = pc;
            if (mem->special(mem->special_user, s, &next_pc)) {
                pc = next_pc;
                s->cia = pc;
                if (pc == return_lr) {
                    stop->reason = PPU_STOP_RETURN;
                    stop->pc = pc;
                    stop->target = pc;
                    stop->steps = steps + 1;
                    return;
                }
                continue;
            }
        }
        uint32_t raw = 0;
        if (!read32(mem, pc, &raw)) {
            stop->reason = PPU_STOP_FAULT;
            stop->pc = pc;
            stop->steps = steps;
            return;
        }
        PpuInsn in;
        ppu_decode(raw, pc, &in);
        s->cia = pc;
        uint32_t next = pc + 4;
        bool fault = false;
        uint32_t target = in.target;

        switch (in.op) {
        case PPU_OP_UNKNOWN:
            stop->reason = PPU_STOP_UNSUPPORTED;
            stop->pc = pc;
            stop->steps = steps;
            stop->raw = raw;
            stop->insn = in;
            return;
        case PPU_OP_SC:
            stop->reason = PPU_STOP_SYSCALL;
            stop->pc = pc;
            stop->target = pc + 4;
            stop->steps = steps;
            stop->insn = in;
            return;
        case PPU_OP_SYNC:
        case PPU_OP_ISYNC:
        case PPU_OP_DCBT:
        case PPU_OP_DCBTST:
        case PPU_OP_DCBA:
        case PPU_OP_DCBF:
        case PPU_OP_DCBST:
        case PPU_OP_ICBI:
            break;
        case PPU_OP_DCBZ: {
            const uint32_t ea = ea_indexed(s, in) & ~127u;
            for (uint32_t i = 0; i < 128; i++) {
                uint8_t zero = 0;
                if (!mw(mem, ea + i, &zero, 1)) { fault = true; break; }
            }
            break;
        }
        case PPU_OP_B:
            if (in.lk) s->lr = (uint64_t)pc + 4;
            next = target;
            break;
        case PPU_OP_BC:
            if (branch_condition(s, in)) {
                if (in.lk) s->lr = (uint64_t)pc + 4;
                next = target;
            }
            break;
        case PPU_OP_BCLR:
            if (branch_condition(s, in)) {
                uint32_t lr = (uint32_t)(s->lr & ~3ull);
                if (in.lk) s->lr = (uint64_t)pc + 4;
                if (!in.lk && lr == return_lr) {
                    stop->reason = PPU_STOP_RETURN;
                    stop->pc = pc;
                    stop->target = lr;
                    stop->steps = steps + 1;
                    stop->insn = in;
                    return;
                }
                next = lr;
            }
            break;
        case PPU_OP_BCCTR:
            if (branch_condition(s, in)) {
                uint32_t ctr = (uint32_t)(s->ctr & ~3ull);
                if (in.lk) s->lr = (uint64_t)pc + 4;
                if (!in.lk && ctr == return_lr) {
                    stop->reason = PPU_STOP_RETURN;
                    stop->pc = pc;
                    stop->target = ctr;
                    stop->steps = steps + 1;
                    stop->insn = in;
                    return;
                }
                next = ctr;
            }
            break;
        case PPU_OP_CRAND:
        case PPU_OP_CROR:
        case PPU_OP_CRXOR:
        case PPU_OP_CRNOR:
        case PPU_OP_CRNAND:
        case PPU_OP_CREQV:
        case PPU_OP_CRANDC:
        case PPU_OP_CRORC: {
            int a = cr_bit(s, in.cr_ba), b = cr_bit(s, in.cr_bb);
            int v = 0;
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
            cr_set_bit(s, in.cr_bt, v);
            break;
        }
        case PPU_OP_MCRF:
            cr_set_field(s, in.cr_bt >> 2, cr_get_field(s, in.cr_ba >> 2));
            break;
        case PPU_OP_ADDI:
            s->gpr[in.rd] = (in.ra ? s->gpr[in.ra] : 0) + (int64_t)in.simm;
            break;
        case PPU_OP_ADDIS:
            s->gpr[in.rd] = (in.ra ? s->gpr[in.ra] : 0) +
                            (int64_t)(int32_t)((uint32_t)in.simm << 16);
            break;
        case PPU_OP_ADDIC: {
            uint64_t a = s->gpr[in.ra];
            uint64_t r = a + (uint64_t)(int64_t)in.simm;
            s->gpr[in.rd] = r;
            xer_set_ca(s, r < a);
            break;
        }
        case PPU_OP_ADDIC_DOT: {
            uint64_t a = s->gpr[in.ra];
            uint64_t r = a + (uint64_t)(int64_t)in.simm;
            s->gpr[in.rd] = r;
            xer_set_ca(s, r < a);
            set_cr0_value(s, (int64_t)r);
            break;
        }
        case PPU_OP_SUBFIC: {
            uint64_t a = s->gpr[in.ra];
            uint64_t b = (uint64_t)(int64_t)in.simm;
            s->gpr[in.rd] = b - a;
            xer_set_ca(s, b >= a);
            break;
        }
        case PPU_OP_MULLI:
            s->gpr[in.rd] = s->gpr[in.ra] * (uint64_t)(int64_t)in.simm;
            break;
        case PPU_OP_ORI:
            s->gpr[in.ra] = s->gpr[in.rd] | in.imm;
            break;
        case PPU_OP_ORIS:
            s->gpr[in.ra] = s->gpr[in.rd] | ((uint64_t)in.imm << 16);
            break;
        case PPU_OP_XORI:
            s->gpr[in.ra] = s->gpr[in.rd] ^ in.imm;
            break;
        case PPU_OP_XORIS:
            s->gpr[in.ra] = s->gpr[in.rd] ^ ((uint64_t)in.imm << 16);
            break;
        case PPU_OP_ANDI_DOT:
            s->gpr[in.ra] = s->gpr[in.rd] & in.imm;
            set_cr0_value(s, (int64_t)s->gpr[in.ra]);
            break;
        case PPU_OP_ANDIS_DOT:
            s->gpr[in.ra] = s->gpr[in.rd] & ((uint64_t)in.imm << 16);
            set_cr0_value(s, (int64_t)s->gpr[in.ra]);
            break;
        case PPU_OP_CMP:
        case PPU_OP_CMPL:
            if (in.l_bit)
                set_cr_compare(s, in.bf, (int64_t)s->gpr[in.ra], (int64_t)s->gpr[in.rb]);
            else
                set_cr_compare(s, in.bf, (int64_t)(int32_t)s->gpr[in.ra],
                               (int64_t)(int32_t)s->gpr[in.rb]);
            if (in.op == PPU_OP_CMPL) {
                if (in.l_bit)
                    set_cr_compare_u(s, in.bf, s->gpr[in.ra], s->gpr[in.rb]);
                else
                    set_cr_compare_u(s, in.bf, (uint32_t)s->gpr[in.ra],
                                     (uint32_t)s->gpr[in.rb]);
            }
            break;
        case PPU_OP_CMPI:
        case PPU_OP_CMPLI:
            if (in.op == PPU_OP_CMPI) {
                int64_t b = (int64_t)in.simm;
                if (in.l_bit) set_cr_compare(s, in.bf, (int64_t)s->gpr[in.ra], b);
                else set_cr_compare(s, in.bf, (int64_t)(int32_t)s->gpr[in.ra], b);
            } else {
                uint64_t b = in.imm;
                if (in.l_bit) set_cr_compare_u(s, in.bf, s->gpr[in.ra], b);
                else set_cr_compare_u(s, in.bf, (uint32_t)s->gpr[in.ra], (uint32_t)b);
            }
            break;
        case PPU_OP_ADD: s->gpr[in.rd] = s->gpr[in.ra] + s->gpr[in.rb]; break;
        case PPU_OP_ADDC:
            {
                uint64_t a = s->gpr[in.ra], b = s->gpr[in.rb];
                uint64_t r = a + b;
                s->gpr[in.rd] = r;
                xer_set_ca(s, r < a);
            }
            break;
        case PPU_OP_ADDE:
            {
                uint64_t ca = xer_ca(s);
                uint64_t a = s->gpr[in.ra], b = s->gpr[in.rb];
                uint64_t s1 = a + b, co = s1 < a;
                uint64_t r = s1 + ca;
                co |= r < s1;
                s->gpr[in.rd] = r;
                xer_set_ca(s, (uint32_t)co);
            }
            break;
        case PPU_OP_ADDME:
            {
                uint64_t ca = xer_ca(s), a = s->gpr[in.ra], b = ~0ull;
                uint64_t s1 = a + b, co = s1 < a;
                uint64_t r = s1 + ca;
                co |= r < s1;
                s->gpr[in.rd] = r;
                xer_set_ca(s, (uint32_t)co);
            }
            break;
        case PPU_OP_ADDZE:
            {
                uint64_t ca = xer_ca(s), a = s->gpr[in.ra];
                uint64_t r = a + ca;
                s->gpr[in.rd] = r;
                xer_set_ca(s, r < a);
            }
            break;
        case PPU_OP_SUBF: s->gpr[in.rd] = s->gpr[in.rb] - s->gpr[in.ra]; break;
        case PPU_OP_SUBFC:
            {
                uint64_t a = ~s->gpr[in.ra], b = s->gpr[in.rb];
                uint64_t s1 = a + b, co = s1 < a;
                uint64_t r = s1 + 1;
                co |= r < s1;
                s->gpr[in.rd] = r;
                xer_set_ca(s, (uint32_t)co);
            }
            break;
        case PPU_OP_SUBFE:
            {
                uint64_t ca = xer_ca(s), a = ~s->gpr[in.ra], b = s->gpr[in.rb];
                uint64_t s1 = a + b, co = s1 < a;
                uint64_t r = s1 + ca;
                co |= r < s1;
                s->gpr[in.rd] = r;
                xer_set_ca(s, (uint32_t)co);
            }
            break;
        case PPU_OP_SUBFME:
            {
                uint64_t ca = xer_ca(s), a = ~s->gpr[in.ra], b = ~0ull;
                uint64_t s1 = a + b, co = s1 < a;
                uint64_t r = s1 + ca;
                co |= r < s1;
                s->gpr[in.rd] = r;
                xer_set_ca(s, (uint32_t)co);
            }
            break;
        case PPU_OP_SUBFZE:
            {
                uint64_t ca = xer_ca(s), a = ~s->gpr[in.ra];
                uint64_t r = a + ca;
                s->gpr[in.rd] = r;
                xer_set_ca(s, (ca && r == 0));
            }
            break;
        case PPU_OP_NEG:
            s->gpr[in.rd] = (uint64_t)0 - s->gpr[in.ra];
            break;
        case PPU_OP_MULLW:
            s->gpr[in.rd] = (uint64_t)(int64_t)(int32_t)((uint32_t)s->gpr[in.ra] *
                                                        (uint32_t)s->gpr[in.rb]);
            break;
        case PPU_OP_MULLD:
            s->gpr[in.rd] = s->gpr[in.ra] * s->gpr[in.rb];
            break;
        case PPU_OP_MULHW:
            s->gpr[in.rd] = (uint64_t)(int64_t)(int32_t)
                (((int64_t)(int32_t)s->gpr[in.ra] * (int64_t)(int32_t)s->gpr[in.rb]) >> 32);
            break;
        case PPU_OP_MULHWU:
            s->gpr[in.rd] = (uint32_t)(((uint64_t)(uint32_t)s->gpr[in.ra] *
                                        (uint64_t)(uint32_t)s->gpr[in.rb]) >> 32);
            break;
        case PPU_OP_MULHD:
            {
                __int128 p = (__int128)(int64_t)s->gpr[in.ra] * (__int128)(int64_t)s->gpr[in.rb];
                s->gpr[in.rd] = (uint64_t)(p >> 64);
            }
            break;
        case PPU_OP_MULHDU:
            {
                unsigned __int128 p = (unsigned __int128)s->gpr[in.ra] * s->gpr[in.rb];
                s->gpr[in.rd] = (uint64_t)(p >> 64);
            }
            break;
        case PPU_OP_DIVW:
            {
                int32_t a = (int32_t)s->gpr[in.ra], b = (int32_t)s->gpr[in.rb];
                s->gpr[in.rd] = (b == 0 || (a == std::numeric_limits<int32_t>::min() && b == -1))
                                ? 0u : (uint32_t)(a / b);
            }
            break;
        case PPU_OP_DIVWU:
            {
                uint32_t a = (uint32_t)s->gpr[in.ra], b = (uint32_t)s->gpr[in.rb];
                s->gpr[in.rd] = b ? (uint32_t)(a / b) : 0u;
            }
            break;
        case PPU_OP_DIVD:
            {
                int64_t a = (int64_t)s->gpr[in.ra], b = (int64_t)s->gpr[in.rb];
                s->gpr[in.rd] = (b == 0 || (a == std::numeric_limits<int64_t>::min() && b == -1))
                                ? 0u : (uint64_t)(a / b);
            }
            break;
        case PPU_OP_DIVDU:
            {
                uint64_t b = s->gpr[in.rb];
                s->gpr[in.rd] = b ? s->gpr[in.ra] / b : 0u;
            }
            break;
        case PPU_OP_AND: s->gpr[in.ra] = s->gpr[in.rd] & s->gpr[in.rb]; break;
        case PPU_OP_OR:  s->gpr[in.ra] = s->gpr[in.rd] | s->gpr[in.rb]; break;
        case PPU_OP_XOR: s->gpr[in.ra] = s->gpr[in.rd] ^ s->gpr[in.rb]; break;
        case PPU_OP_NAND: s->gpr[in.ra] = ~(s->gpr[in.rd] & s->gpr[in.rb]); break;
        case PPU_OP_NOR:  s->gpr[in.ra] = ~(s->gpr[in.rd] | s->gpr[in.rb]); break;
        case PPU_OP_EQV:  s->gpr[in.ra] = ~(s->gpr[in.rd] ^ s->gpr[in.rb]); break;
        case PPU_OP_ANDC: s->gpr[in.ra] = s->gpr[in.rd] & ~s->gpr[in.rb]; break;
        case PPU_OP_ORC:  s->gpr[in.ra] = s->gpr[in.rd] | ~s->gpr[in.rb]; break;
        case PPU_OP_EXTSB: s->gpr[in.ra] = (uint64_t)(int64_t)(int8_t)s->gpr[in.rd]; break;
        case PPU_OP_EXTSH: s->gpr[in.ra] = (uint64_t)(int64_t)(int16_t)s->gpr[in.rd]; break;
        case PPU_OP_EXTSW: s->gpr[in.ra] = (uint64_t)(int64_t)(int32_t)s->gpr[in.rd]; break;
        case PPU_OP_CNTLZW:
            s->gpr[in.ra] = (uint32_t)s->gpr[in.rd] ? (uint32_t)__builtin_clz((uint32_t)s->gpr[in.rd]) : 32u;
            break;
        case PPU_OP_CNTLZD:
            s->gpr[in.ra] = s->gpr[in.rd] ? (uint64_t)__builtin_clzll(s->gpr[in.rd]) : 64u;
            break;
        case PPU_OP_SLW:
            s->gpr[in.ra] = (s->gpr[in.rb] & 0x20) ? 0u :
                            (uint64_t)((uint32_t)s->gpr[in.rd] << (s->gpr[in.rb] & 0x1f));
            break;
        case PPU_OP_SRW:
            s->gpr[in.ra] = (s->gpr[in.rb] & 0x20) ? 0u :
                            (uint64_t)((uint32_t)s->gpr[in.rd] >> (s->gpr[in.rb] & 0x1f));
            break;
        case PPU_OP_SRAW:
            s->gpr[in.ra] = (uint64_t)sraw(&s->xer, (int32_t)s->gpr[in.rd], (int)(s->gpr[in.rb] & 0x3f));
            break;
        case PPU_OP_SRAWI:
            s->gpr[in.ra] = (uint64_t)sraw(&s->xer, (int32_t)s->gpr[in.rd], in.sh);
            break;
        case PPU_OP_SLD:
            s->gpr[in.ra] = (s->gpr[in.rb] & 0x40) ? 0u :
                            (s->gpr[in.rd] << (s->gpr[in.rb] & 0x3f));
            break;
        case PPU_OP_SRD:
            s->gpr[in.ra] = (s->gpr[in.rb] & 0x40) ? 0u :
                            (s->gpr[in.rd] >> (s->gpr[in.rb] & 0x3f));
            break;
        case PPU_OP_SRAD:
            s->gpr[in.ra] = (uint64_t)srad(&s->xer, (int64_t)s->gpr[in.rd], (int)(s->gpr[in.rb] & 0x7f));
            break;
        case PPU_OP_SRADI:
            s->gpr[in.ra] = (uint64_t)srad(&s->xer, (int64_t)s->gpr[in.rd], in.sh);
            break;
        case PPU_OP_RLWINM:
            s->gpr[in.ra] = rlw64(s->gpr[in.rd], in.sh, in.mb, in.me, 0, false);
            break;
        case PPU_OP_RLWIMI:
            s->gpr[in.ra] = rlw64(s->gpr[in.rd], in.sh, in.mb, in.me, s->gpr[in.ra], true);
            break;
        case PPU_OP_RLWNM:
            s->gpr[in.ra] = rlw64(s->gpr[in.rd], (int)(s->gpr[in.rb] & 31), in.mb, in.me, 0, false);
            break;
        case PPU_OP_RLDICL:
            s->gpr[in.ra] = rotl64(s->gpr[in.rd], in.sh) & mask64(in.mb, 63);
            break;
        case PPU_OP_RLDICR:
            s->gpr[in.ra] = rotl64(s->gpr[in.rd], in.sh) & mask64(0, in.mb);
            break;
        case PPU_OP_RLDIC:
            s->gpr[in.ra] = rotl64(s->gpr[in.rd], in.sh) & mask64(in.mb, 63 - in.sh);
            break;
        case PPU_OP_RLDIMI:
            {
                uint64_t m = mask64(in.mb, 63 - in.sh);
                s->gpr[in.ra] = (rotl64(s->gpr[in.rd], in.sh) & m) | (s->gpr[in.ra] & ~m);
            }
            break;
        case PPU_OP_RLDCL:
            s->gpr[in.ra] = rotl64(s->gpr[in.rd], (unsigned)(s->gpr[in.rb] & 63)) & mask64(in.mb, 63);
            break;
        case PPU_OP_RLDCR:
            s->gpr[in.ra] = rotl64(s->gpr[in.rd], (unsigned)(s->gpr[in.rb] & 63)) & mask64(0, in.mb);
            break;
        case PPU_OP_MFSPR:
            {
                uint64_t v = 0;
                switch (in.spr) {
                case 1: v = s->xer; break;
                case 8: v = s->lr; break;
                case 9: v = s->ctr; break;
                case 256: v = s->vrsave; break;
                case 287: v = 0x00710000u; break; /* PVR: Cell PPU */
                default: v = 0; break;
                }
                s->gpr[in.rd] = v;
            }
            break;
        case PPU_OP_MTSPR:
            {
                uint64_t v = s->gpr[in.rd];
                switch (in.spr) {
                case 1: s->xer = (uint32_t)v; break;
                case 8: s->lr = v; break;
                case 9: s->ctr = v; break;
                case 256: s->vrsave = (uint32_t)v; break;
                default: break;
                }
            }
            break;
        case PPU_OP_MFCR: s->gpr[in.rd] = s->cr; break;
        case PPU_OP_MTCRF:
            {
                uint32_t src = (uint32_t)s->gpr[in.rd];
                for (int bf = 0; bf < 8; bf++) {
                    if (in.crm & (0x80u >> bf))
                        cr_set_field(s, bf, (src >> cr_shift(bf)) & 0xfu);
                }
            }
            break;
        case PPU_OP_LWZ: case PPU_OP_LWZU:
            {
                uint32_t ea = ea_disp(s, in), v;
                if (!read32(mem, ea, &v)) { fault = true; break; }
                s->gpr[in.rd] = v;
                if (in.op == PPU_OP_LWZU && in.ra) s->gpr[in.ra] = ea;
            }
            break;
        case PPU_OP_LBZ: case PPU_OP_LBZU:
            {
                uint32_t ea = ea_disp(s, in); uint8_t v;
                if (!mr(mem, ea, &v, 1)) { fault = true; break; }
                s->gpr[in.rd] = v;
                if (in.op == PPU_OP_LBZU && in.ra) s->gpr[in.ra] = ea;
            }
            break;
        case PPU_OP_LHZ: case PPU_OP_LHZU: case PPU_OP_LHA: case PPU_OP_LHAU:
            {
                uint32_t ea = ea_disp(s, in); uint16_t h;
                if (!read16(mem, ea, &h)) { fault = true; break; }
                s->gpr[in.rd] = (in.op == PPU_OP_LHA || in.op == PPU_OP_LHAU)
                                ? (uint64_t)(int64_t)(int16_t)h : (uint64_t)h;
                if ((in.op == PPU_OP_LHZU || in.op == PPU_OP_LHAU) && in.ra) s->gpr[in.ra] = ea;
            }
            break;
        case PPU_OP_LWZX: case PPU_OP_LWZUX:
            {
                uint32_t ea = ea_indexed(s, in), v;
                if (!read32(mem, ea, &v)) { fault = true; break; }
                s->gpr[in.rd] = v;
                if (in.op == PPU_OP_LWZUX && in.ra) s->gpr[in.ra] = ea;
            }
            break;
        case PPU_OP_LBZX: case PPU_OP_LBZUX:
            {
                uint32_t ea = ea_indexed(s, in); uint8_t v;
                if (!mr(mem, ea, &v, 1)) { fault = true; break; }
                s->gpr[in.rd] = v;
                if (in.op == PPU_OP_LBZUX && in.ra) s->gpr[in.ra] = ea;
            }
            break;
        case PPU_OP_LHZX: case PPU_OP_LHZUX: case PPU_OP_LHAX: case PPU_OP_LHAUX:
            {
                uint32_t ea = ea_indexed(s, in); uint16_t h;
                if (!read16(mem, ea, &h)) { fault = true; break; }
                s->gpr[in.rd] = (in.op == PPU_OP_LHAX || in.op == PPU_OP_LHAUX)
                                ? (uint64_t)(int64_t)(int16_t)h : (uint64_t)h;
                if ((in.op == PPU_OP_LHZUX || in.op == PPU_OP_LHAUX) && in.ra) s->gpr[in.ra] = ea;
            }
            break;
        case PPU_OP_LD: case PPU_OP_LDU:
            {
                uint32_t ea = ea_disp(s, in); uint64_t v;
                if (!read64(mem, ea, &v)) { fault = true; break; }
                s->gpr[in.rd] = v;
                if (in.op == PPU_OP_LDU && in.ra) s->gpr[in.ra] = ea;
            }
            break;
        case PPU_OP_LDX: case PPU_OP_LDUX:
            {
                uint32_t ea = ea_indexed(s, in); uint64_t v;
                if (!read64(mem, ea, &v)) { fault = true; break; }
                s->gpr[in.rd] = v;
                if (in.op == PPU_OP_LDUX && in.ra) s->gpr[in.ra] = ea;
            }
            break;
        case PPU_OP_LWA: case PPU_OP_LWAX: case PPU_OP_LWAUX:
            {
                uint32_t ea = (in.op == PPU_OP_LWA) ? ea_disp(s, in) : ea_indexed(s, in);
                uint32_t v;
                if (!read32(mem, ea, &v)) { fault = true; break; }
                s->gpr[in.rd] = (uint64_t)(int64_t)(int32_t)v;
                if ((in.op == PPU_OP_LWA && in.ra && in.ra != 0) ||
                    (in.op == PPU_OP_LWAUX && in.ra)) { /* nothing for plain lwa */ }
                if (in.op == PPU_OP_LWAUX && in.ra) s->gpr[in.ra] = ea;
            }
            break;
        case PPU_OP_LWBRX:
            {
                uint32_t v;
                if (!read32(mem, ea_indexed(s, in), &v)) { fault = true; break; }
                s->gpr[in.rd] = __builtin_bswap32(v);
            }
            break;
        case PPU_OP_LHBRX:
            {
                uint16_t v;
                if (!read16(mem, ea_indexed(s, in), &v)) { fault = true; break; }
                s->gpr[in.rd] = __builtin_bswap16(v);
            }
            break;
        case PPU_OP_LDBRX:
            {
                uint64_t v;
                if (!read64(mem, ea_indexed(s, in), &v)) { fault = true; break; }
                s->gpr[in.rd] = __builtin_bswap64(v);
            }
            break;
        case PPU_OP_STW: case PPU_OP_STWU:
            {
                uint32_t ea = ea_disp(s, in);
                if (!write32(mem, ea, (uint32_t)s->gpr[in.rd])) { fault = true; break; }
                if (in.op == PPU_OP_STWU && in.ra) s->gpr[in.ra] = ea;
            }
            break;
        case PPU_OP_STB: case PPU_OP_STBU:
            {
                uint32_t ea = ea_disp(s, in); uint8_t v = (uint8_t)s->gpr[in.rd];
                if (!mw(mem, ea, &v, 1)) { fault = true; break; }
                if (in.op == PPU_OP_STBU && in.ra) s->gpr[in.ra] = ea;
            }
            break;
        case PPU_OP_STH: case PPU_OP_STHU:
            {
                uint32_t ea = ea_disp(s, in);
                if (!write16(mem, ea, (uint16_t)s->gpr[in.rd])) { fault = true; break; }
                if (in.op == PPU_OP_STHU && in.ra) s->gpr[in.ra] = ea;
            }
            break;
        case PPU_OP_STWX: case PPU_OP_STWUX:
            {
                uint32_t ea = ea_indexed(s, in);
                if (!write32(mem, ea, (uint32_t)s->gpr[in.rd])) { fault = true; break; }
                if (in.op == PPU_OP_STWUX && in.ra) s->gpr[in.ra] = ea;
            }
            break;
        case PPU_OP_STBX: case PPU_OP_STBUX:
            {
                uint32_t ea = ea_indexed(s, in); uint8_t v = (uint8_t)s->gpr[in.rd];
                if (!mw(mem, ea, &v, 1)) { fault = true; break; }
                if (in.op == PPU_OP_STBUX && in.ra) s->gpr[in.ra] = ea;
            }
            break;
        case PPU_OP_STHX: case PPU_OP_STHUX:
            {
                uint32_t ea = ea_indexed(s, in);
                if (!write16(mem, ea, (uint16_t)s->gpr[in.rd])) { fault = true; break; }
                if (in.op == PPU_OP_STHUX && in.ra) s->gpr[in.ra] = ea;
            }
            break;
        case PPU_OP_STD: case PPU_OP_STDU:
            {
                uint32_t ea = ea_disp(s, in);
                if (!write64(mem, ea, s->gpr[in.rd])) { fault = true; break; }
                if (in.op == PPU_OP_STDU && in.ra) s->gpr[in.ra] = ea;
            }
            break;
        case PPU_OP_STDX: case PPU_OP_STDUX:
            {
                uint32_t ea = ea_indexed(s, in);
                if (!write64(mem, ea, s->gpr[in.rd])) { fault = true; break; }
                if (in.op == PPU_OP_STDUX && in.ra) s->gpr[in.ra] = ea;
            }
            break;
        case PPU_OP_STWBRX:
            if (!write32(mem, ea_indexed(s, in), __builtin_bswap32((uint32_t)s->gpr[in.rd]))) fault = true;
            break;
        case PPU_OP_STHBRX:
            if (!write16(mem, ea_indexed(s, in), __builtin_bswap16((uint16_t)s->gpr[in.rd]))) fault = true;
            break;
        case PPU_OP_STDBRX:
            if (!write64(mem, ea_indexed(s, in), __builtin_bswap64(s->gpr[in.rd]))) fault = true;
            break;
        case PPU_OP_LWARX:
            {
                uint32_t ea = ea_indexed(s, in), v;
                if (!read32(mem, ea, &v)) { fault = true; break; }
                s->gpr[in.rd] = v;
                if (dcps3_ppu_reservation_open) dcps3_ppu_reservation_open(s, ea, v);
                else { s->reserve_addr = ea; s->reserve_value = v; s->reserve_valid = 1; }
            }
            break;
        case PPU_OP_LDARX:
            {
                uint32_t ea = ea_indexed(s, in); uint64_t v;
                if (!read64(mem, ea, &v)) { fault = true; break; }
                s->gpr[in.rd] = v;
                if (dcps3_ppu_reservation_open) dcps3_ppu_reservation_open(s, ea, v);
                else { s->reserve_addr = ea; s->reserve_value = v; s->reserve_valid = 1; }
            }
            break;
        case PPU_OP_STWCX:
            {
                const uint32_t ea = ea_indexed(s, in);
                int ok = 0;
                if (s->reserve_valid && s->reserve_addr == ea) {
                    const uint32_t expected = (uint32_t)s->reserve_value;
                    const uint32_t val = (uint32_t)s->gpr[in.rd];
                    if (dcps3_ppu_store_conditional32) {
                        ok = dcps3_ppu_store_conditional32(s, ea, expected, val);
                    } else {
                        uint32_t cur;
                        if (!read32(mem, ea, &cur)) { fault = true; break; }
                        if (cur == expected) {
                            if (!write32(mem, ea, val)) { fault = true; break; }
                            ok = 1;
                        }
                    }
                }
                cr_set_field(s, 0, (ok ? 2u : 0u) | xer_so(s));
                s->reserve_valid = 0;
            }
            break;
        case PPU_OP_STDCX:
            {
                const uint32_t ea = ea_indexed(s, in);
                int ok = 0;
                if (s->reserve_valid && s->reserve_addr == ea) {
                    if (dcps3_ppu_store_conditional64) {
                        ok = dcps3_ppu_store_conditional64(s, ea, s->reserve_value, s->gpr[in.rd]);
                    } else {
                        uint64_t cur;
                        if (!read64(mem, ea, &cur)) { fault = true; break; }
                        if (cur == s->reserve_value) {
                            if (!write64(mem, ea, s->gpr[in.rd])) { fault = true; break; }
                            ok = 1;
                        }
                    }
                }
                cr_set_field(s, 0, (ok ? 2u : 0u) | xer_so(s));
                s->reserve_valid = 0;
            }
            break;
        case PPU_OP_LFS: case PPU_OP_LFSU: case PPU_OP_LFSX: case PPU_OP_LFSUX:
            {
                uint32_t ea = (in.op == PPU_OP_LFS || in.op == PPU_OP_LFSU)
                              ? ea_disp(s, in) : ea_indexed(s, in);
                uint32_t bits;
                if (!read32(mem, ea, &bits)) { fault = true; break; }
                float f; memcpy(&f, &bits, 4);
                s->fpr[in.rd] = (double)f;
                if ((in.op == PPU_OP_LFSU || in.op == PPU_OP_LFSUX) && in.ra) s->gpr[in.ra] = ea;
            }
            break;
        case PPU_OP_LFD: case PPU_OP_LFDU: case PPU_OP_LFDX: case PPU_OP_LFDUX:
            {
                uint32_t ea = (in.op == PPU_OP_LFD || in.op == PPU_OP_LFDU)
                              ? ea_disp(s, in) : ea_indexed(s, in);
                uint64_t bits;
                if (!read64(mem, ea, &bits)) { fault = true; break; }
                double d; memcpy(&d, &bits, 8);
                s->fpr[in.rd] = d;
                if ((in.op == PPU_OP_LFDU || in.op == PPU_OP_LFDUX) && in.ra) s->gpr[in.ra] = ea;
            }
            break;
        case PPU_OP_STFS: case PPU_OP_STFSU: case PPU_OP_STFSX: case PPU_OP_STFSUX:
            {
                uint32_t ea = (in.op == PPU_OP_STFS || in.op == PPU_OP_STFSU)
                              ? ea_disp(s, in) : ea_indexed(s, in);
                float f = (float)s->fpr[in.rd];
                uint32_t bits; memcpy(&bits, &f, 4);
                if (!write32(mem, ea, bits)) { fault = true; break; }
                if ((in.op == PPU_OP_STFSU || in.op == PPU_OP_STFSUX) && in.ra) s->gpr[in.ra] = ea;
            }
            break;
        case PPU_OP_STFD: case PPU_OP_STFDU: case PPU_OP_STFDX: case PPU_OP_STFDUX:
            {
                uint32_t ea = (in.op == PPU_OP_STFD || in.op == PPU_OP_STFDU)
                              ? ea_disp(s, in) : ea_indexed(s, in);
                double d = s->fpr[in.rd];
                uint64_t bits; memcpy(&bits, &d, 8);
                if (!write64(mem, ea, bits)) { fault = true; break; }
                if ((in.op == PPU_OP_STFDU || in.op == PPU_OP_STFDUX) && in.ra) s->gpr[in.ra] = ea;
            }
            break;
        case PPU_OP_STFIWX:
            {
                const uint32_t ea = ea_indexed(s, in);
                uint64_t bits;
                memcpy(&bits, &s->fpr[in.rd], 8);
                if (!write32(mem, ea, (uint32_t)bits)) { fault = true; break; }
            }
            break;
        case PPU_OP_FADD: s->fpr[in.rd] = s->fpr[in.ra] + s->fpr[in.rb]; break;
        case PPU_OP_FSUB: s->fpr[in.rd] = s->fpr[in.ra] - s->fpr[in.rb]; break;
        case PPU_OP_FMUL: s->fpr[in.rd] = s->fpr[in.ra] * s->fpr[in.frc]; break;
        case PPU_OP_FDIV: s->fpr[in.rd] = s->fpr[in.ra] / s->fpr[in.rb]; break;
        case PPU_OP_FMADD: s->fpr[in.rd] = std::fma(s->fpr[in.ra], s->fpr[in.frc], s->fpr[in.rb]); break;
        case PPU_OP_FMSUB: s->fpr[in.rd] = std::fma(s->fpr[in.ra], s->fpr[in.frc], -s->fpr[in.rb]); break;
        case PPU_OP_FNMADD: s->fpr[in.rd] = -std::fma(s->fpr[in.ra], s->fpr[in.frc], s->fpr[in.rb]); break;
        case PPU_OP_FNMSUB: s->fpr[in.rd] = -std::fma(s->fpr[in.ra], s->fpr[in.frc], -s->fpr[in.rb]); break;
        case PPU_OP_FADD_S: s->fpr[in.rd] = (double)((float)s->fpr[in.ra] + (float)s->fpr[in.rb]); break;
        case PPU_OP_FSUB_S: s->fpr[in.rd] = (double)((float)s->fpr[in.ra] - (float)s->fpr[in.rb]); break;
        case PPU_OP_FMUL_S: s->fpr[in.rd] = (double)((float)s->fpr[in.ra] * (float)s->fpr[in.frc]); break;
        case PPU_OP_FDIV_S: s->fpr[in.rd] = (double)((float)s->fpr[in.ra] / (float)s->fpr[in.rb]); break;
        case PPU_OP_FMADD_S: s->fpr[in.rd] = (double)std::fma((float)s->fpr[in.ra], (float)s->fpr[in.frc], (float)s->fpr[in.rb]); break;
        case PPU_OP_FMSUB_S: s->fpr[in.rd] = (double)std::fma((float)s->fpr[in.ra], (float)s->fpr[in.frc], -(float)s->fpr[in.rb]); break;
        case PPU_OP_FNMADD_S: s->fpr[in.rd] = -(double)std::fma((float)s->fpr[in.ra], (float)s->fpr[in.frc], (float)s->fpr[in.rb]); break;
        case PPU_OP_FNMSUB_S: s->fpr[in.rd] = -(double)std::fma((float)s->fpr[in.ra], (float)s->fpr[in.frc], -(float)s->fpr[in.rb]); break;
        case PPU_OP_FSQRT: s->fpr[in.rd] = std::sqrt(s->fpr[in.rb]); break;
        case PPU_OP_FSQRT_S: s->fpr[in.rd] = (double)std::sqrt((float)s->fpr[in.rb]); break;
        case PPU_OP_FRSP: s->fpr[in.rd] = (double)(float)s->fpr[in.rb]; break;
        case PPU_OP_FMR: s->fpr[in.rd] = s->fpr[in.rb]; break;
        case PPU_OP_FNEG: s->fpr[in.rd] = -s->fpr[in.rb]; break;
        case PPU_OP_FABS: s->fpr[in.rd] = std::fabs(s->fpr[in.rb]); break;
        case PPU_OP_FNABS: s->fpr[in.rd] = -std::fabs(s->fpr[in.rb]); break;
        case PPU_OP_FCTIW:
        case PPU_OP_FCTIWZ:
            {
                double d = s->fpr[in.rb];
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
                memcpy(&s->fpr[in.rd], &bits, 8);
            }
            break;
        case PPU_OP_FCTID:
        case PPU_OP_FCTIDZ:
            {
                const double d = s->fpr[in.rb];
                uint64_t bits;
                if (std::isnan(d)) {
                    bits = 0x8000000000000000ull;
                } else {
                    const double r = (in.op == PPU_OP_FCTIDZ) ? std::trunc(d) : std::nearbyint(d);
                    if (r >= 9223372036854775807.0)
                        bits = 0x7FFFFFFFFFFFFFFFull;
                    else if (r <= -9223372036854775808.0)
                        bits = 0x8000000000000000ull;
                    else
                        bits = (uint64_t)(int64_t)r;
                }
                memcpy(&s->fpr[in.rd], &bits, 8);
            }
            break;
        case PPU_OP_FCFID:
            {
                uint64_t bits;
                memcpy(&bits, &s->fpr[in.rb], 8);
                s->fpr[in.rd] = (double)(int64_t)bits;
            }
            break;
        case PPU_OP_FCMPU:
        case PPU_OP_FCMPO:
            {
                double a = s->fpr[in.ra], b = s->fpr[in.rb];
                uint32_t c = (std::isnan(a) || std::isnan(b)) ? 1u :
                             (a < b) ? 8u : (a > b) ? 4u : 2u;
                cr_set_field(s, in.bf, c);
            }
            break;
        case PPU_OP_FSEL:
            s->fpr[in.rd] = !(s->fpr[in.ra] < 0.0) ? s->fpr[in.frc] : s->fpr[in.rb];
            break;
        case PPU_OP_VMX:
            if (!ppu_vmx_exec(s, mem, in, &fault)) {
                stop->reason = PPU_STOP_UNSUPPORTED;
                stop->pc = pc;
                stop->steps = steps;
                stop->raw = raw;
                stop->insn = in;
                return;
            }
            break;
        default:
            stop->reason = PPU_STOP_UNSUPPORTED;
            stop->pc = pc;
            stop->steps = steps;
            stop->raw = raw;
            stop->insn = in;
            return;
        }
        if (fault) {
            stop->reason = PPU_STOP_FAULT;
            stop->pc = pc;
            stop->steps = steps;
            stop->raw = raw;
            stop->insn = in;
            return;
        }
        if (next == pc) { /* self-loop: keep running until step limit */ }
        pc = next;
    }
    stop->reason = PPU_STOP_STEP_LIMIT;
    stop->pc = pc;
    stop->steps = max_steps;
}

/* ------------------------------- selftest ------------------------------- */

namespace {
struct TestMem {
    uint8_t byte[0x1000];
};
bool test_read(void* u, uint32_t ea, void* out, size_t n)
{
    TestMem* m = (TestMem*)u;
    if (ea > sizeof(m->byte) || n > sizeof(m->byte) - ea) return false;
    memcpy(out, m->byte + ea, n);
    return true;
}
bool test_write(void* u, uint32_t ea, const void* in, size_t n)
{
    TestMem* m = (TestMem*)u;
    if (ea > sizeof(m->byte) || n > sizeof(m->byte) - ea) return false;
    memcpy(m->byte + ea, in, n);
    return true;
}
bool fail_msg(char* err, size_t n, const char* msg)
{
    if (err && n) snprintf(err, n, "%s", msg);
    return false;
}
void put_words(TestMem* m, uint32_t base, const uint32_t* words, size_t count)
{
    for (size_t i = 0; i < count; i++) put32(m->byte + base + i * 4, words[i]);
}
} // namespace

bool ppu_interp_selftest(char* err, size_t err_size)
{
    TestMem tm{};
    PpuMemory mem{&tm, test_read, test_write};
    PpuState s;

    /* addi r3,r0,5; addi r4,r0,7; add r5,r3,r4; stw r5,0x100(r0); mr r3,r5; blr */
    uint32_t code[] = {
        0x38600005u, /* addi r3,r0,5 */
        0x38800007u, /* addi r4,r0,7 */
        0x7ca32214u, /* add r5,r3,r4 */
        0x90a10100u, /* stw r5,0x100(r1) -- r1 below is set? use r0 base */
        0x7ca32b78u, /* mr r3,r5 (or r3,r5) */
        0x4e800020u, /* blr */
    };
    put_words(&tm, 0, code, sizeof code / sizeof code[0]);
    PpuStop st;
    ppu_interp_run(&s, &mem, 0, 0, 100, &st);
    if (st.reason != PPU_STOP_RETURN)
        return fail_msg(err, err_size, "basic program did not return");
    if (s.gpr[3] != 12)
        return fail_msg(err, err_size, "basic add result wrong");

    /* Branch/compare: addi r3,0,0; addi r4,0,5; loop add r3,r3,r4; addi r4,r4,-1; cmpwi r4,0; bne loop; blr */
    memset(&tm, 0, sizeof tm);
    s = PpuState();
    uint32_t loop[] = {
        0x38600000u, /* addi r3,0,0 */
        0x38800005u, /* addi r4,0,5 */
        0x7c632214u, /* add r3,r3,r4 */
        0x3884ffffu, /* addi r4,r4,-1 */
        0x2c040000u, /* cmpwi r4,0 */
        0x4082fff4u, /* bne loop-12 -> target 8? target 0x8? */
        0x4e800020u,
    };
    /* Build bne target explicitly to the `add` at offset 8. */
    uint32_t bne = 0x40820000u | (uint32_t)((8 - 20) & 0xfffc);
    loop[5] = bne;
    put_words(&tm, 0, loop, sizeof loop / sizeof loop[0]);
    ppu_interp_run(&s, &mem, 0, 0, 100, &st);
    if (st.reason != PPU_STOP_RETURN || s.gpr[3] != 15)
        return fail_msg(err, err_size, "loop/branch result wrong");

    /* FP/load-store: addi r3,0,0x200; lfd f0,0(r3); fadd f1,f0,f0;
     * stfd f1,8(r3); blr */
    memset(&tm, 0, sizeof tm);
    s = PpuState();
    double d = 3.5;
    uint64_t dbits; memcpy(&dbits, &d, 8);
    put64(tm.byte + 0x200, dbits);
    uint32_t fp2[] = {
        0x38600200u, /* addi r3,0,0x200 */
        0xc8030000u, /* lfd f0,0(r3) */
        0xfc20002au, /* fadd f1,f0,f0 */
        0xd8230008u, /* stfd f1,8(r3) */
        0x4e800020u,
    };
    /* Encode fadd f1,f0,f0: A-form: op63, frD=1, frA=0, frB=0, frC=0, XO5=21, Rc=0.
     * 63<<26 | 1<<21 | 21<<1 = 0xFC20002A. */
    put_words(&tm, 0, fp2, sizeof fp2 / sizeof fp2[0]);
    ppu_interp_run(&s, &mem, 0, 0, 100, &st);
    if (st.reason != PPU_STOP_RETURN || s.fpr[1] != 7.0)
        return fail_msg(err, err_size, "FP add result wrong");
    double stored; uint64_t sb = be64(tm.byte + 0x208); memcpy(&stored, &sb, 8);
    if (stored != 7.0) return fail_msg(err, err_size, "stfd result wrong");

    /* bclr to a nonzero LR target must jump to LR, not overwrite it with 0. */
    memset(&tm, 0, sizeof tm);
    s = PpuState();
    s.lr = 0x20;
    uint32_t blr_words[] = {
        0x4E800020u, /* 0x00: bclr */
        0x38600009u, /* 0x20: li r3,9 */
        0x38000000u, /* 0x24: li r0,0 */
        0x7C0803A6u, /* 0x28: mtlr r0 */
        0x4E800020u, /* 0x2C: blr */
    };
    put_words(&tm, 0, &blr_words[0], 1);
    put_words(&tm, 0x20, &blr_words[1], 4);
    ppu_interp_run(&s, &mem, 0, 0, 100, &st);
    if (st.reason != PPU_STOP_RETURN || s.gpr[3] != 9)
        return fail_msg(err, err_size, "nonzero bclr target result wrong");

    /* addic uses GPR0 when rA=0 (unlike addi's li form). */
    memset(&tm, 0, sizeof tm);
    s = PpuState();
    uint32_t addic_words[] = {
        0x38000100u, /* li r0,0x100 */
        0x30000010u, /* addic r0,r0,0x10 */
        0x4E800020u, /* blr */
    };
    put_words(&tm, 0, addic_words, sizeof addic_words / sizeof addic_words[0]);
    ppu_interp_run(&s, &mem, 0, 0, 100, &st);
    if (st.reason != PPU_STOP_RETURN || s.gpr[0] != 0x110)
        return fail_msg(err, err_size, "addic r0 result wrong");

    /* Decoder sanity for SPR / CR / vector of unsupported. */
    PpuInsn di;
    if (!ppu_decode(0x7c0802a6u, 0, &di) || di.op != PPU_OP_MFSPR || di.spr != 8)
        return fail_msg(err, err_size, "mflr decode wrong");
    if (!ppu_decode(0x7c0803a6u, 0, &di) || di.op != PPU_OP_MTSPR || di.spr != 8)
        return fail_msg(err, err_size, "mtlr decode wrong");
    if (!ppu_decode(0x4e800020u, 0, &di) || di.op != PPU_OP_BCLR)
        return fail_msg(err, err_size, "blr decode wrong");

    if (err && err_size) err[0] = '\0';
    return true;
}
