#include "ppu_vmx_exec.h"
#include "ppu_vmx.h"

#include <cmath>
#include <cstdint>
#include <cstring>

namespace {

bool vread(const PpuMemory* mem, uint32_t ea, void* out, size_t n)
{
    return mem && mem->read && mem->read(mem->user, ea, out, n);
}

bool vwrite(const PpuMemory* mem, uint32_t ea, const void* in, size_t n)
{
    return mem && mem->write && mem->write(mem->user, ea, in, n);
}

uint32_t vw(const uint8_t* v, int i)
{
    return ((uint32_t)v[4 * i] << 24) | ((uint32_t)v[4 * i + 1] << 16) |
           ((uint32_t)v[4 * i + 2] << 8) | v[4 * i + 3];
}

void vsw(uint8_t* v, int i, uint32_t x)
{
    v[4 * i] = (uint8_t)(x >> 24);
    v[4 * i + 1] = (uint8_t)(x >> 16);
    v[4 * i + 2] = (uint8_t)(x >> 8);
    v[4 * i + 3] = (uint8_t)x;
}

void set_cr6(PpuState* s, uint32_t nibble)
{
    s->cr = (s->cr & ~(0xFu << 4)) | ((nibble & 0xFu) << 4);
}

void vbitop(uint8_t* d, const uint8_t* a, const uint8_t* b, int op)
{
    uint8_t r[16];
    for (int i = 0; i < 16; i++) {
        switch (op) {
        case 0: r[i] = a[i] & b[i]; break;
        case 1: r[i] = a[i] & (uint8_t)~b[i]; break;
        case 2: r[i] = a[i] | b[i]; break;
        case 3: r[i] = a[i] ^ b[i]; break;
        default: r[i] = (uint8_t)~(a[i] | b[i]); break;
        }
    }
    memcpy(d, r, 16);
}

void vsel(uint8_t* d, const uint8_t* a, const uint8_t* b, const uint8_t* c)
{
    uint8_t r[16];
    for (int i = 0; i < 16; i++) r[i] = (a[i] & (uint8_t)~c[i]) | (b[i] & c[i]);
    memcpy(d, r, 16);
}

void vperm(uint8_t* d, const uint8_t* a, const uint8_t* b, const uint8_t* c)
{
    uint8_t r[16];
    for (int i = 0; i < 16; i++) {
        const uint32_t sel = c[i] & 0x1fu;
        r[i] = sel < 16 ? a[sel] : b[sel - 16];
    }
    memcpy(d, r, 16);
}

void vsldoi(uint8_t* d, const uint8_t* a, const uint8_t* b, unsigned sh)
{
    uint8_t r[16];
    sh &= 15;
    for (int i = 0; i < 16; i++) r[i] = (i + (int)sh < 16) ? a[i + sh] : b[i + sh - 16];
    memcpy(d, r, 16);
}

void vmrg(uint8_t* d, const uint8_t* a, const uint8_t* b, int esz, bool high)
{
    uint8_t r[16];
    const int n = 16 / esz;
    const int half = n / 2;
    const int start = high ? 0 : half;
    for (int i = 0; i < half; i++) {
        memcpy(r + (2 * i) * esz, a + (start + i) * esz, (size_t)esz);
        memcpy(r + (2 * i + 1) * esz, b + (start + i) * esz, (size_t)esz);
    }
    memcpy(d, r, 16);
}

void vsplat_simm(uint8_t* d, int simm, int esz)
{
    simm = (int8_t)(simm & 0xff);
    if (simm & 0x20) simm |= ~0x3f;
    uint8_t r[16];
    if (esz == 1) {
        memset(r, (uint8_t)simm, 16);
    } else if (esz == 2) {
        const uint16_t v = (uint16_t)(int16_t)simm;
        for (int i = 0; i < 8; i++) {
            r[2 * i] = (uint8_t)(v >> 8);
            r[2 * i + 1] = (uint8_t)v;
        }
    } else {
        const uint32_t v = (uint32_t)(int32_t)simm;
        for (int i = 0; i < 4; i++) vsw(r, i, v);
    }
    memcpy(d, r, 16);
}

void vsplat_elem(uint8_t* d, const uint8_t* b, unsigned idx, int esz)
{
    uint8_t r[16];
    const int n = 16 / esz;
    idx &= (unsigned)(n - 1);
    for (int i = 0; i < n; i++) memcpy(r + i * esz, b + idx * esz, (size_t)esz);
    memcpy(d, r, 16);
}

void vmod_addsub(uint8_t* d, const uint8_t* a, const uint8_t* b, int esz, bool sub)
{
    uint8_t r[16];
    const int n = 16 / esz;
    for (int i = 0; i < n; i++) {
        if (esz == 1) {
            r[i] = (uint8_t)(sub ? a[i] - b[i] : a[i] + b[i]);
        } else if (esz == 2) {
            const uint16_t x = (uint16_t)(a[2 * i] << 8 | a[2 * i + 1]);
            const uint16_t y = (uint16_t)(b[2 * i] << 8 | b[2 * i + 1]);
            const uint16_t z = sub ? (uint16_t)(x - y) : (uint16_t)(x + y);
            r[2 * i] = (uint8_t)(z >> 8); r[2 * i + 1] = (uint8_t)z;
        } else {
            const uint32_t x = vw(a, i), y = vw(b, i);
            vsw(r, i, sub ? x - y : x + y);
        }
    }
    memcpy(d, r, 16);
}

void vminmax(uint8_t* d, const uint8_t* a, const uint8_t* b, int esz,
             bool is_signed, bool is_max)
{
    uint8_t r[16];
    const int n = 16 / esz;
    for (int i = 0; i < n; i++) {
        int64_t x, y;
        if (esz == 1) {
            x = is_signed ? (int8_t)a[i] : a[i];
            y = is_signed ? (int8_t)b[i] : b[i];
        } else if (esz == 2) {
            const uint16_t ux = (uint16_t)(a[2 * i] << 8 | a[2 * i + 1]);
            const uint16_t uy = (uint16_t)(b[2 * i] << 8 | b[2 * i + 1]);
            x = is_signed ? (int16_t)ux : ux;
            y = is_signed ? (int16_t)uy : uy;
        } else {
            const uint32_t ux = vw(a, i), uy = vw(b, i);
            x = is_signed ? (int32_t)ux : ux;
            y = is_signed ? (int32_t)uy : uy;
        }
        const int64_t z = is_max ? (x > y ? x : y) : (x < y ? x : y);
        if (esz == 1) r[i] = (uint8_t)z;
        else if (esz == 2) {
            r[2 * i] = (uint8_t)((uint16_t)z >> 8);
            r[2 * i + 1] = (uint8_t)z;
        } else vsw(r, i, (uint32_t)z);
    }
    memcpy(d, r, 16);
}

bool rc_bit(uint32_t raw)
{
    return ((raw >> 10) & 1u) != 0;
}

} // namespace

bool ppu_vmx_exec(PpuState* s, const PpuMemory* mem, const PpuInsn& in, bool* fault)
{
    const uint32_t raw = in.raw;
    const uint32_t opcd = raw >> 26;
    const int vd = in.rd;
    const int va = in.ra;
    const int vb = in.rb;
    const int vc = in.frc;
    uint8_t* dst = s->vr[vd];
    const uint8_t* a = s->vr[va];
    const uint8_t* b = s->vr[vb];
    const uint8_t* c = s->vr[vc];
    uint32_t* vscr = &s->vscr;

    if (opcd == 31) {
        const uint32_t xo = (raw >> 1) & 0x3ffu;
        const uint32_t ea = (uint32_t)((in.ra ? s->gpr[in.ra] : 0) + s->gpr[in.rb]);
        uint8_t r[16];
        switch (xo) {
        case 103: case 359: { /* lvx / lvxl */
            const uint32_t al = ea & ~15u;
            if (!vread(mem, al, r, 16)) { *fault = true; return true; }
            memcpy(dst, r, 16);
            return true;
        }
        case 231: case 487: { /* stvx / stvxl */
            const uint32_t al = ea & ~15u;
            if (!vwrite(mem, al, s->vr[vd], 16)) { *fault = true; return true; }
            return true;
        }
        case 6: { /* lvsl */
            const uint32_t base = ea & 15u;
            for (int i = 0; i < 16; i++) r[i] = (uint8_t)(base + (uint32_t)i);
            memcpy(dst, r, 16);
            return true;
        }
        case 38: { /* lvsr */
            const uint32_t base = 16u - (ea & 15u);
            for (int i = 0; i < 16; i++) r[i] = (uint8_t)(base + (uint32_t)i);
            memcpy(dst, r, 16);
            return true;
        }
        case 519: case 775: { /* lvlx / lvlxl */
            const uint32_t sh = ea & 15u;
            if (!vread(mem, ea & ~15u, r, 16)) { *fault = true; return true; }
            uint8_t o[16];
            for (int i = 0; i < 16; i++) o[i] = (i + (int)sh < 16) ? r[i + sh] : 0;
            memcpy(dst, o, 16);
            return true;
        }
        case 551: case 807: { /* lvrx / lvrxl */
            const uint32_t sh = ea & 15u;
            if (!sh) { memset(dst, 0, 16); return true; }
            if (!vread(mem, ea & ~15u, r, 16)) { *fault = true; return true; }
            uint8_t o[16] = {};
            for (int i = 0; i < 16; i++) {
                const int k = i + (int)sh - 16;
                if (k >= 0) o[i] = r[k];
            }
            memcpy(dst, o, 16);
            return true;
        }
        case 647: case 903: { /* stvlx / stvlxl */
            const uint32_t sh = ea & 15u;
            if (!vwrite(mem, ea, s->vr[vd], 16u - sh)) { *fault = true; }
            return true;
        }
        case 679: case 935: { /* stvrx / stvrxl */
            const uint32_t sh = ea & 15u;
            if (sh && !vwrite(mem, ea - sh, s->vr[vd] + (16u - sh), sh)) { *fault = true; }
            return true;
        }
        case 7: case 39: case 71: case 135: case 167: case 199: {
            const int sz = (xo == 7 || xo == 135) ? 1 : (xo == 39 || xo == 167) ? 2 : 4;
            const uint32_t al = ea & ~(uint32_t)(sz - 1);
            const uint32_t loff = al & 15u;
            if (xo == 7 || xo == 39 || xo == 71) {
                memset(dst, 0, 16);
                if (!vread(mem, al, dst + loff, (size_t)sz)) { *fault = true; }
            } else {
                if (!vwrite(mem, al, s->vr[vd] + loff, (size_t)sz)) { *fault = true; }
            }
            return true;
        }
        default:
            return false;
        }
    }

    if (opcd != 4) return false;

    const uint32_t xo_full = raw & 0x7ffu;
    const uint32_t xo10 = raw & 0x3ffu;
    const uint32_t xo6 = raw & 0x3fu;

    /* VA-form (6-bit XO). */
    switch (xo6) {
    case 32: vmx_vmhaddshs(dst, a, b, c, vscr); return true;
    case 33: vmx_vmhraddshs(dst, a, b, c, vscr); return true;
    case 34: vmx_vmladduhm(dst, a, b, c); return true;
    case 36: vmx_vmsumubm(dst, a, b, c); return true;
    case 37: vmx_vmsummbm(dst, a, b, c); return true;
    case 38: vmx_vmsumuhm(dst, a, b, c); return true;
    case 39: vmx_vmsumuhs(dst, a, b, c, vscr); return true;
    case 40: vmx_vmsumshm(dst, a, b, c); return true;
    case 41: vmx_vmsumshs(dst, a, b, c, vscr); return true;
    case 42: vsel(dst, a, b, c); return true;
    case 43: vperm(dst, a, b, c); return true;
    case 44: vsldoi(dst, a, b, (unsigned)(vc & 15)); return true;
    case 46: vmx_vmaddfp(dst, a, b, c, *vscr); return true;
    case 47: vmx_vnmsubfp(dst, a, b, c, *vscr); return true;
    default: break;
    }

    /* Float compares and integer compares with Rc. */
    {
        uint32_t cr6 = 0;
        bool is_cmp = true;
        switch (xo10) {
        case 6:   cr6 = vmx_vcmpequb(dst, a, b); break;
        case 70:  cr6 = vmx_vcmpequh(dst, a, b); break;
        case 134: cr6 = vmx_vcmpequw(dst, a, b); break;
        case 198: cr6 = vmx_vcmpeqfp(dst, a, b); break;
        case 966: cr6 = vmx_vcmpbfp(dst, a, b); break;
        case 454: cr6 = vmx_vcmpgefp(dst, a, b); break;
        case 710: cr6 = vmx_vcmpgtfp(dst, a, b); break;
        case 774: cr6 = vmx_vcmpgtsb(dst, a, b); break;
        case 838: cr6 = vmx_vcmpgtsh(dst, a, b); break;
        case 902: cr6 = vmx_vcmpgtsw(dst, a, b); break;
        case 518: cr6 = vmx_vcmpgtub(dst, a, b); break;
        case 582: cr6 = vmx_vcmpgtuh(dst, a, b); break;
        case 646: cr6 = vmx_vcmpgtuw(dst, a, b); break;
        default: is_cmp = false; break;
        }
        if (is_cmp) {
            if (rc_bit(raw)) set_cr6(s, cr6);
            return true;
        }
    }

    switch (xo_full) {
    /* Float arithmetic / estimates / rounds. */
    case 10:   vmx_vaddfp(dst, a, b, *vscr); return true;
    case 74:   vmx_vsubfp(dst, a, b, *vscr); return true;
    case 1034: vmx_vmaxfp(dst, a, b, *vscr); return true;
    case 1098: vmx_vminfp(dst, a, b, *vscr); return true;
    case 266:  vmx_vrefp(dst, b, *vscr); return true;
    case 330:  vmx_vrsqrtefp(dst, b, *vscr); return true;
    case 394:  vmx_vexptefp(dst, b, *vscr); return true;
    case 458:  vmx_vlogefp(dst, b, *vscr); return true;
    case 522:  vmx_vrfin(dst, b, *vscr); return true;
    case 586:  vmx_vrfiz(dst, b, *vscr); return true;
    case 650:  vmx_vrfip(dst, b, *vscr); return true;
    case 714:  vmx_vrfim(dst, b, *vscr); return true;

    /* Integer add/sub modulo. */
    case 0:   vmod_addsub(dst, a, b, 1, false); return true;
    case 64:  vmod_addsub(dst, a, b, 2, false); return true;
    case 128: vmod_addsub(dst, a, b, 4, false); return true;
    case 1024: vmod_addsub(dst, a, b, 1, true); return true;
    case 1088: vmod_addsub(dst, a, b, 2, true); return true;
    case 1152: vmod_addsub(dst, a, b, 4, true); return true;

    /* Saturating add/sub. */
    case 512: vmx_vaddubs(dst, a, b, vscr); return true;
    case 576: vmx_vadduhs(dst, a, b, vscr); return true;
    case 640: vmx_vadduws(dst, a, b, vscr); return true;
    case 768: vmx_vaddsbs(dst, a, b, vscr); return true;
    case 832: vmx_vaddshs(dst, a, b, vscr); return true;
    case 896: vmx_vaddsws(dst, a, b, vscr); return true;
    case 1536: vmx_vsububs(dst, a, b, vscr); return true;
    case 1600: vmx_vsubuhs(dst, a, b, vscr); return true;
    case 1664: vmx_vsubuws(dst, a, b, vscr); return true;
    case 1792: vmx_vsubsbs(dst, a, b, vscr); return true;
    case 1856: vmx_vsubshs(dst, a, b, vscr); return true;
    case 1920: vmx_vsubsws(dst, a, b, vscr); return true;

    /* Min/max. */
    case 2:   vminmax(dst, a, b, 1, false, true); return true;
    case 66:  vminmax(dst, a, b, 2, false, true); return true;
    case 130: vminmax(dst, a, b, 4, false, true); return true;
    case 258: vminmax(dst, a, b, 1, true, true); return true;
    case 322: vminmax(dst, a, b, 2, true, true); return true;
    case 386: vminmax(dst, a, b, 4, true, true); return true;
    case 514: vminmax(dst, a, b, 1, false, false); return true;
    case 578: vminmax(dst, a, b, 2, false, false); return true;
    case 642: vminmax(dst, a, b, 4, false, false); return true;
    case 770: vminmax(dst, a, b, 1, true, false); return true;
    case 834: vminmax(dst, a, b, 2, true, false); return true;
    case 898: vminmax(dst, a, b, 4, true, false); return true;

    /* Logical. */
    case 1028: vbitop(dst, a, b, 0); return true;
    case 1092: vbitop(dst, a, b, 1); return true;
    case 1156: vbitop(dst, a, b, 2); return true;
    case 1220: vbitop(dst, a, b, 3); return true;
    case 1284: vbitop(dst, a, b, 4); return true;

    /* Shift / rotate. */
    case 260: vmx_vslb(dst, a, b); return true;
    case 324: vmx_vslh(dst, a, b); return true;
    case 388: vmx_vslw(dst, a, b); return true;
    case 516: vmx_vsrb(dst, a, b); return true;
    case 580: vmx_vsrh(dst, a, b); return true;
    case 644: vmx_vsrw(dst, a, b); return true;
    case 772: vmx_vsrab(dst, a, b); return true;
    case 836: vmx_vsrah(dst, a, b); return true;
    case 900: vmx_vsraw(dst, a, b); return true;
    case 4:   vmx_vrlb(dst, a, b); return true;
    case 68:  vmx_vrlh(dst, a, b); return true;
    case 132: vmx_vrlw(dst, a, b); return true;
    case 452: vmx_vsl(dst, a, b); return true;
    case 708: vmx_vsr(dst, a, b); return true;
    case 1036: vmx_vslo(dst, a, b); return true;
    case 1100: vmx_vsro(dst, a, b); return true;

    /* Merge. */
    case 12:  vmrg(dst, a, b, 1, true); return true;
    case 76:  vmrg(dst, a, b, 2, true); return true;
    case 140: vmrg(dst, a, b, 4, true); return true;
    case 268: vmrg(dst, a, b, 1, false); return true;
    case 332: vmrg(dst, a, b, 2, false); return true;
    case 396: vmrg(dst, a, b, 4, false); return true;

    /* Pack/unpack. */
    case 14:  vmx_vpkuhum(dst, a, b, vscr); return true;
    case 78:  vmx_vpkuwum(dst, a, b, vscr); return true;
    case 142: vmx_vpkuhus(dst, a, b, vscr); return true;
    case 206: vmx_vpkuwus(dst, a, b, vscr); return true;
    case 270: vmx_vpkshus(dst, a, b, vscr); return true;
    case 334: vmx_vpkswus(dst, a, b, vscr); return true;
    case 398: vmx_vpkshss(dst, a, b, vscr); return true;
    case 462: vmx_vpkswss(dst, a, b, vscr); return true;
    case 526: vmx_vupksb(dst, b, 0); return true;
    case 590: vmx_vupksh(dst, b, 0); return true;
    case 654: vmx_vupksb(dst, b, 1); return true;
    case 718: vmx_vupksh(dst, b, 1); return true;

    /* Average. */
    case 1026: vmx_vavgub(dst, a, b); return true;
    case 1090: vmx_vavguh(dst, a, b); return true;
    case 1154: vmx_vavguw(dst, a, b); return true;
    case 1282: vmx_vavgsb(dst, a, b); return true;
    case 1346: vmx_vavgsh(dst, a, b); return true;
    case 1410: vmx_vavgsw(dst, a, b); return true;

    /* Multiply. */
    case 8:   vmx_vmuloub(dst, a, b); return true;
    case 72:  vmx_vmulouh(dst, a, b); return true;
    case 264: vmx_vmulosb(dst, a, b); return true;
    case 328: vmx_vmulosh(dst, a, b); return true;
    case 520: vmx_vmuleub(dst, a, b); return true;
    case 584: vmx_vmuleuh(dst, a, b); return true;
    case 776: vmx_vmulesb(dst, a, b); return true;
    case 840: vmx_vmulesh(dst, a, b); return true;

    /* Carry and sum-across. */
    case 384: vmx_vaddcuw(dst, a, b); return true;
    case 1408: vmx_vsubcuw(dst, a, b); return true;
    case 1928: vmx_vsumsws(dst, a, b, vscr); return true;
    case 1672: vmx_vsum2sws(dst, a, b, vscr); return true;
    case 1544: vmx_vsum4ubs(dst, a, b, vscr); return true;
    case 1800: vmx_vsum4sbs(dst, a, b, vscr); return true;
    case 1608: vmx_vsum4shs(dst, a, b, vscr); return true;

    /* Splat immediate and element. */
    case 780: vsplat_simm(dst, (int)(va >= 16 ? va - 32 : va), 1); return true;
    case 844: vsplat_simm(dst, (int)(va >= 16 ? va - 32 : va), 2); return true;
    case 908: vsplat_simm(dst, (int)(va >= 16 ? va - 32 : va), 4); return true;
    case 524: vsplat_elem(dst, b, (unsigned)va, 1); return true;
    case 588: vsplat_elem(dst, b, (unsigned)va, 2); return true;
    case 652: vsplat_elem(dst, b, (unsigned)va, 4); return true;

    /* Float/integer converts. */
    case 778: vmx_vcfux(dst, b, (unsigned)va); return true;
    case 842: vmx_vcfsx(dst, b, (unsigned)va); return true;
    case 906: vmx_vctuxs(dst, b, (unsigned)va, vscr); return true;
    case 970: vmx_vctsxs(dst, b, (unsigned)va, vscr); return true;

    /* VSCR moves. */
    case 1540: { memset(dst, 0, 16); dst[13] = (uint8_t)(s->vscr >> 16); dst[15] = (uint8_t)s->vscr; return true; }
    case 1604: {
        s->vscr = ((uint32_t)b[12] << 24) | ((uint32_t)b[13] << 16) |
                  ((uint32_t)b[14] << 8) | b[15];
        s->vscr &= 0x00010001u;
        return true;
    }
    default: break;
    }
    return false;
}
