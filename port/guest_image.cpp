#include "guest_image.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace {

uint16_t be16(const uint8_t* p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

uint32_t be32(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

uint64_t be64(const uint8_t* p)
{
    return ((uint64_t)be32(p) << 32) | be32(p + 4);
}

bool range_ok(uint64_t off, uint64_t count, uint64_t esize, uint64_t size)
{
    if (count == 0) return true;
    if (esize == 0 || off > size || count > (size - off) / esize) return false;
    return off + count * esize <= size;
}

struct ElfFile {
    std::vector<uint8_t> bytes;
    std::vector<Dcps3GuestSegment> segments;

    bool read_vaddr(uint64_t va, void* dst, size_t n) const
    {
        for (const auto& s : segments) {
            if (va < s.vaddr || va - s.vaddr >= s.filesz) continue;
            uint64_t rel = va - s.vaddr;
            if ((uint64_t)n > s.filesz - rel) return false;
            uint64_t off = s.offset + rel;
            if (off > bytes.size() || (uint64_t)n > bytes.size() - off) return false;
            memcpy(dst, bytes.data() + off, n);
            return true;
        }
        return false;
    }

    bool read_u8(uint64_t va, uint8_t* out) const { return read_vaddr(va, out, 1); }
    bool read_u16(uint64_t va, uint16_t* out) const
    {
        uint8_t b[2];
        if (!read_vaddr(va, b, sizeof b)) return false;
        *out = be16(b);
        return true;
    }
    bool read_u32(uint64_t va, uint32_t* out) const
    {
        uint8_t b[4];
        if (!read_vaddr(va, b, sizeof b)) return false;
        *out = be32(b);
        return true;
    }

    std::string read_cstr(uint64_t va, size_t maxlen = 64) const
    {
        std::string out;
        for (size_t i = 0; i < maxlen; i++) {
            uint8_t c;
            if (!read_u8(va + i, &c) || c == 0) break;
            out.push_back((char)c);
        }
        return out;
    }
};

bool read_file(const char* path, std::vector<uint8_t>* out, std::string* error)
{
    FILE* f = fopen(path, "rb");
    if (!f) {
        if (error) *error = "cannot open EBOOT.ELF";
        return false;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        if (error) *error = "cannot seek EBOOT.ELF";
        return false;
    }
    long sz = ftell(f);
    if (sz <= 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        if (error) *error = "EBOOT.ELF is empty or unreadable";
        return false;
    }
    out->resize((size_t)sz);
    size_t got = fread(out->data(), 1, out->size(), f);
    fclose(f);
    if (got != out->size()) {
        if (error) *error = "short read of EBOOT.ELF";
        return false;
    }
    return true;
}

struct CodeRange {
    uint32_t lo, hi;
};

struct SpuExecSegment {
    uint32_t off, addr, filesz;
};

constexpr uint32_t kSpuLocalStoreSize = 256u * 1024u;

bool validate_spu_elf(const std::vector<uint8_t>& file, uint64_t off, uint64_t* out_size,
                      uint32_t* out_entry)
{
    if (off > file.size()) return false;
    const uint64_t avail = file.size() - off;
    if (avail < 52) return false;
    const uint8_t* h = file.data() + off;
    if (memcmp(h, "\x7F" "ELF\x01\x02\x01", 7) != 0) return false;
    if (be16(h + 18) != 23) return false; /* EM_SPU */
    if (be32(h + 20) != 1) return false;
    uint16_t kind = be16(h + 16);
    if (kind != 2 && kind != 3) return false;
    uint32_t entry = be32(h + 24);
    uint32_t phoff = be32(h + 28);
    uint32_t shoff = be32(h + 32);
    uint16_t ehsize = be16(h + 40);
    uint16_t phentsize = be16(h + 42);
    uint16_t phnum = be16(h + 44);
    uint16_t shentsize = be16(h + 46);
    uint16_t shnum = be16(h + 48);
    uint16_t shstr = be16(h + 50);
    if (ehsize != 52 || phnum == 0 || phentsize != 32 || phoff < 52) return false;
    if (phnum == 0xffff || shnum == 0xffff || shstr == 0xffff) return false;
    auto extent = [&](uint64_t start, uint64_t size) -> bool {
        return start <= avail && size <= avail - start;
    };
    if (!extent(phoff, (uint64_t)phentsize * phnum)) return false;
    if (shnum) {
        if (shentsize != 40 || shoff < 52 ||
            !extent(shoff, (uint64_t)shentsize * shnum)) return false;
        if (shstr != 0 && shstr >= shnum) return false;
    } else {
        if (shoff != 0 || shstr != 0) return false;
    }
    uint64_t end = shnum ? (uint64_t)shoff + (uint64_t)shentsize * shnum : 0;
    if (phoff + (uint64_t)phentsize * phnum > end)
        end = phoff + (uint64_t)phentsize * phnum;

    std::vector<SpuExecSegment> exec;
    int loads = 0;
    for (uint16_t i = 0; i < phnum; i++) {
        const uint8_t* ph = h + phoff + (size_t)i * phentsize;
        uint32_t typ = be32(ph + 0);
        uint32_t foff = be32(ph + 4);
        uint32_t addr = be32(ph + 8);
        uint32_t filesz = be32(ph + 16);
        uint32_t memsz = be32(ph + 20);
        uint32_t flags = be32(ph + 24);
        uint32_t align = be32(ph + 28);
        if (!extent(foff, filesz)) return false;
        if ((uint64_t)foff + filesz > end) end = (uint64_t)foff + filesz;
        if (typ == 1) {
            if (filesz > memsz || addr > kSpuLocalStoreSize ||
                memsz > kSpuLocalStoreSize - addr) return false;
            if (!(align == 0 || align == 1 || (align & (align - 1)) == 0)) return false;
            loads++;
            if ((flags & 1) && filesz) {
                if ((addr & 3) || (filesz & 3)) return false;
                exec.push_back({foff, addr, filesz});
            }
        }
    }
    if (!loads) return false;
    if (entry >= kSpuLocalStoreSize || (entry & 3)) return false;

    for (uint16_t i = 0; i < shnum; i++) {
        const uint8_t* sh = h + shoff + (size_t)i * shentsize;
        uint32_t typ = be32(sh + 4);
        uint32_t flags = be32(sh + 8);
        uint32_t addr = be32(sh + 12);
        uint32_t soff = be32(sh + 16);
        uint32_t size = be32(sh + 20);
        uint32_t link = be32(sh + 24);
        uint32_t align = be32(sh + 32);
        uint32_t entsize = be32(sh + 36);
        if (typ != 8) {
            if (!extent(soff, size)) return false;
            if ((uint64_t)soff + size > end) end = (uint64_t)soff + size;
        }
        if (!(align == 0 || align == 1 || (align & (align - 1)) == 0)) return false;
        if (typ == 2) {
            if (entsize != 16 || (size & 15) || link >= shnum) return false;
        }
        if ((flags & 4) && size) {
            if (typ == 8 || (addr & 3) || (size & 3)) return false;
            bool mapped = false;
            for (const auto& p : exec) {
                if (addr >= p.addr && addr + size <= p.addr + p.filesz &&
                    (int64_t)soff - (int64_t)p.off == (int64_t)addr - (int64_t)p.addr) {
                    mapped = true;
                    break;
                }
            }
            if (!mapped) return false;
        }
    }
    uint64_t min_end = std::max<uint64_t>(52, (uint64_t)phoff + (uint64_t)phentsize * phnum);
    if (end < min_end) return false;
    if (out_size) *out_size = end;
    if (out_entry) *out_entry = entry;
    return true;
}

void scan_spu_images(const std::vector<uint8_t>& file, std::vector<Dcps3GuestSpuImage>* out)
{
    size_t pos = 0;
    while (pos + 4 <= file.size()) {
        const void* p = memchr(file.data() + pos, 0x7f, file.size() - pos);
        if (!p) break;
        size_t off = (size_t)((const uint8_t*)p - file.data());
        if (off + 20 <= file.size() &&
            file[off + 1] == 'E' && file[off + 2] == 'L' && file[off + 3] == 'F' &&
            file[off + 18] == 0 && file[off + 19] == 0x17) {
            uint64_t size = 0;
            uint32_t entry = 0;
            if (validate_spu_elf(file, off, &size, &entry))
                out->push_back({off, size, entry});
        }
        pos = off + 4;
    }
}

bool parse_imports(const ElfFile& ef, const std::vector<uint8_t>& file, uint64_t procparam_vaddr,
                   std::vector<Dcps3GuestImport>* out, std::string* error)
{
    (void)file;
    if (!procparam_vaddr) return true;
    uint8_t hdr[0x20];
    if (!ef.read_vaddr(procparam_vaddr, hdr, sizeof hdr) || be32(hdr + 4) != 0x1B434CECu) {
        if (error) *error = "invalid proc_prx_param import header";
        return false;
    }
    uint32_t start = be32(hdr + 24);
    uint32_t end = be32(hdr + 28);
    if (start > end) {
        if (error) *error = "invalid import libstub range";
        return false;
    }
    struct LibRec {
        std::string name;
        uint32_t nfunc, nid_tbl, stub_tbl;
    };
    std::vector<LibRec> libs;
    uint32_t va = start;
    for (int guard = 0; va < end; guard++) {
        if (guard > 4096) {
            if (error) *error = "too many import libstubs";
            return false;
        }
        uint8_t s_size = 0;
        if (!ef.read_u8(va, &s_size)) break;
        if (s_size == 0) break;
        if (s_size < 0x1c || (uint64_t)va + s_size > (uint64_t)UINT32_MAX) {
            if (error) *error = "invalid import libstub entry";
            return false;
        }
        uint16_t nfunc = 0;
        uint32_t modname_addr = 0, nid_tbl = 0, stub_tbl = 0;
        if (!ef.read_u16(va + 6, &nfunc) ||
            !ef.read_u32(va + 0x10, &modname_addr) ||
            !ef.read_u32(va + 0x14, &nid_tbl) ||
            !ef.read_u32(va + 0x18, &stub_tbl)) {
            if (error) *error = "truncated import libstub";
            return false;
        }
        LibRec r;
        r.nfunc = nfunc;
        r.name = ef.read_cstr(modname_addr);
        r.nid_tbl = nid_tbl;
        r.stub_tbl = stub_tbl;
        libs.push_back(std::move(r));
        va += s_size;
    }
    bool infer = false;
    for (const auto& r : libs)
        if (r.nfunc == 0 && r.nid_tbl && r.stub_tbl) infer = true;
    if (infer) {
        std::vector<uint32_t> nid_starts, stub_starts;
        for (const auto& r : libs) {
            if (r.nid_tbl) nid_starts.push_back(r.nid_tbl);
            if (r.stub_tbl) stub_starts.push_back(r.stub_tbl);
        }
        std::sort(nid_starts.begin(), nid_starts.end());
        std::sort(stub_starts.begin(), stub_starts.end());
        auto span = [](uint32_t s, const std::vector<uint32_t>& starts,
                       bool has_fallback, uint32_t fallback) -> uint32_t {
            bool have = false;
            uint32_t best = 0;
            for (uint32_t x : starts) {
                if (x <= s) continue;
                if (!have || x < best) { best = x; have = true; }
            }
            if (!have) {
                if (!has_fallback) return 0;
                best = fallback;
            }
            if (best <= s) return 0;
            uint32_t n = (best - s) / 4;
            return n;
        };
        for (auto& r : libs) {
            if (r.nfunc == 0 && r.nid_tbl && r.stub_tbl) {
                uint32_t a = span(r.nid_tbl, nid_starts, true, start);
                uint32_t b = span(r.stub_tbl, stub_starts, false, 0);
                uint32_t n = 0;
                if (a > 0 && a <= 4096) n = a;
                if (b > 0 && b <= 4096 && (n == 0 || b < n)) n = b;
                r.nfunc = n;
            }
        }
    }
    for (const auto& r : libs) {
        for (uint32_t i = 0; i < r.nfunc; i++) {
            uint64_t nid_addr = (uint64_t)r.nid_tbl + (uint64_t)i * 4;
            uint64_t stub_addr = (uint64_t)r.stub_tbl + (uint64_t)i * 4;
            if (nid_addr > UINT32_MAX || stub_addr > UINT32_MAX) continue;
            uint32_t nid = 0, stub = 0;
            if (ef.read_u32(nid_addr, &nid) && ef.read_u32(stub_addr, &stub))
                out->push_back({r.name, nid, stub});
        }
    }
    return true;
}

} // namespace

bool dcps3_guest_image_load(const char* path, Dcps3GuestImage* out, std::string* error)
{
    if (!out) return false;
    *out = Dcps3GuestImage();
    ElfFile ef;
    if (!read_file(path, &ef.bytes, error)) return false;
    const auto& data = ef.bytes;
    if (data.size() < 64 || memcmp(data.data(), "\x7F" "ELF", 4) != 0 ||
        data[4] != 2 || data[5] != 2) {
        if (error) *error = "not a 64-bit big-endian ELF";
        return false;
    }
    out->e_type = be16(data.data() + 16);
    if (out->e_type != 2 && out->e_type != 3) {
        if (error) *error = "unsupported ELF type";
        return false;
    }
    if (be16(data.data() + 18) != 21 || be32(data.data() + 20) != 1) {
        if (error) *error = "not a PowerPC64 ELF";
        return false;
    }
    uint64_t entry = be64(data.data() + 24);
    if (entry > UINT32_MAX) {
        if (error) *error = "entry point outside 32-bit guest space";
        return false;
    }
    uint64_t phoff = be64(data.data() + 32);
    uint64_t shoff = be64(data.data() + 40);
    uint16_t phentsize = be16(data.data() + 54);
    uint16_t phnum = be16(data.data() + 56);
    uint16_t shentsize = be16(data.data() + 58);
    uint16_t shnum = be16(data.data() + 60);
    if (phnum == 0 || phentsize < 56 || !range_ok(phoff, phnum, phentsize, data.size())) {
        if (error) *error = "invalid program header table";
        return false;
    }
    uint64_t procparam = 0;
    for (uint16_t i = 0; i < phnum; i++) {
        const uint8_t* ph = data.data() + phoff + (size_t)i * phentsize;
        uint32_t type = be32(ph + 0);
        uint32_t flags = be32(ph + 4);
        uint64_t off = be64(ph + 8);
        uint64_t vaddr = be64(ph + 16);
        uint64_t filesz = be64(ph + 32);
        uint64_t memsz = be64(ph + 40);
        if (type == 0x60000002u) {
            procparam = vaddr;
            continue;
        }
        if (type == 0x60000001u) {
            if (filesz >= 0x20 && off <= data.size() && filesz <= data.size() - off) {
                const uint8_t* pp = data.data() + off;
                if (be32(pp) >= 0x20 && be32(pp) <= filesz && be32(pp + 4) == 0x13BCC5F6u) {
                    uint32_t prio = be32(pp + 0x10);
                    if (prio <= 3071) out->primary_priority = prio;
                }
            }
            continue;
        }
        if (type != 1 || memsz == 0) continue;
        if (off > data.size() || filesz > data.size() - off || filesz > memsz) {
            if (error) *error = "invalid PT_LOAD segment";
            return false;
        }
        if (vaddr > UINT32_MAX || memsz > (uint64_t)UINT32_MAX - vaddr) {
            if (error) *error = "PT_LOAD segment outside 32-bit guest space";
            return false;
        }
        Dcps3GuestSegment seg;
        seg.offset = off;
        seg.vaddr = vaddr;
        seg.filesz = filesz;
        seg.memsz = memsz;
        seg.flags = flags;
        ef.segments.push_back(seg);
    }
    if (ef.segments.empty()) {
        if (error) *error = "no PT_LOAD segments";
        return false;
    }
    out->segments = ef.segments;

    std::vector<CodeRange> code;
    for (const auto& s : ef.segments) {
        if ((s.flags & 1) && s.filesz) {
            uint64_t hi = s.vaddr + s.filesz;
            if (hi > UINT32_MAX) hi = UINT32_MAX;
            code.push_back({(uint32_t)s.vaddr, (uint32_t)hi});
        }
    }
    auto in_code = [&](uint32_t addr) {
        for (const auto& r : code)
            if (addr >= r.lo && addr < r.hi) return true;
        return false;
    };

    if (shnum == 0 || shentsize < 64 || !range_ok(shoff, shnum, shentsize, data.size())) {
        if (error) *error = "missing or invalid ELF section table (needed for OPD)";
        return false;
    }
    bool have_opd = false;
    uint64_t opd_base = 0, opd_size = 0;
    for (uint16_t i = 0; i < shnum; i++) {
        const uint8_t* sh = data.data() + shoff + (size_t)i * shentsize;
        uint64_t addr = be64(sh + 16);
        uint64_t size = be64(sh + 32);
        if (size && addr <= entry && entry - addr < size &&
            (!have_opd || size < opd_size)) {
            have_opd = true;
            opd_base = addr;
            opd_size = size;
        }
    }
    if (!have_opd || opd_size > data.size() || opd_size > (uint64_t)SIZE_MAX) {
        if (error) *error = "OPD section containing e_entry not found";
        return false;
    }
    std::vector<uint8_t> opd_blob((size_t)opd_size);
    if (!ef.read_vaddr(opd_base, opd_blob.data(), opd_blob.size())) {
        if (error) *error = "OPD section is not mapped by PT_LOAD";
        return false;
    }
    out->entry_opd = (uint32_t)entry;
    out->opd_base = (uint32_t)opd_base;
    out->opd_size = (uint32_t)opd_size;
    for (size_t off = 0; off + 8 <= opd_blob.size(); off += 8) {
        uint32_t func = be32(opd_blob.data() + off);
        uint32_t toc = be32(opd_blob.data() + off + 4);
        if (func == 0 && toc == 0) continue;
        if (!in_code(func)) continue;
        out->opds.push_back({(uint32_t)(opd_base + off), func, toc});
    }
    /* First-seen tie behavior matches the Python loader. */
    {
        std::map<uint32_t, size_t> freqs;
        size_t best = 0;
        uint32_t best_toc = 0;
        for (const auto& e : out->opds) {
            size_t c = ++freqs[e.toc];
            if (c > best) {
                best = c;
                best_toc = e.toc;
            }
        }
        out->module_toc = best_toc;
    }
    uint8_t od[8];
    out->entry_code = (uint32_t)entry;
    out->entry_toc = 0;
    if (ef.read_vaddr(entry, od, sizeof od)) {
        uint32_t f = be32(od);
        if (in_code(f)) {
            out->entry_code = f;
            out->entry_toc = be32(od + 4);
        }
    }
    if (!out->entry_toc) out->entry_toc = out->module_toc;

    std::map<uint32_t, std::pair<uint32_t, uint32_t>> fmap;
    for (const auto& e : out->opds) fmap[e.func] = {e.toc, e.opd};
    for (auto it = fmap.begin(); it != fmap.end(); ++it) {
        uint32_t start = it->first;
        uint64_t end = start;
        for (const auto& r : code) {
            if (start >= r.lo && start < r.hi) { end = r.hi; break; }
        }
        auto nxt = std::next(it);
        if (nxt != fmap.end() && (uint64_t)nxt->first <= end) end = nxt->first;
        out->functions.push_back({start, (uint32_t)end, it->second.first, it->second.second});
    }
    if (!parse_imports(ef, data, procparam, &out->imports, error)) return false;
    scan_spu_images(data, &out->spu_images);
    return true;
}

void dcps3_guest_image_inspect(const char* path)
{
    Dcps3GuestImage img;
    std::string err;
    if (!dcps3_guest_image_load(path, &img, &err)) {
        fprintf(stderr, "[guest] parse failed: %s\n", err.c_str());
        return;
    }
    fprintf(stderr,
            "[guest] parsed %s: segments=%zu opd=%zu funcs=%zu imports=%zu spu_images=%zu "
            "entry=0x%08X->0x%08X toc=0x%08X module_toc=0x%08X priority=%u\n",
            path, img.segments.size(), img.opds.size(), img.functions.size(),
            img.imports.size(), img.spu_images.size(), img.entry_opd, img.entry_code,
            img.entry_toc, img.module_toc, img.primary_priority);
    for (const auto& s : img.spu_images)
        fprintf(stderr, "[guest] spu image offset=0x%llX size=%llu entry=0x%08X\n",
                (unsigned long long)s.offset, (unsigned long long)s.size, s.entry);
    fflush(stderr);
}
