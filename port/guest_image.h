/* Generic, game-agnostic parser for a decrypted PS3 PPU ELF (EBOOT.ELF).
 *
 * Phase 2 foundation: extract the metadata a dynamic PPU interpreter/JIT needs
 * without any build-time lift:
 *   - PT_LOAD segments (for mapping/validation)
 *   - OPD descriptors and function ranges (from the section containing e_entry)
 *   - entry OPD -> code/TOC resolution
 *   - firmware import stubs (PT_PROCPARAM / libstub tables)
 *   - valid embedded SPU ELF images (stored for the SPU interpreter/JIT)
 *
 * The parser is deliberately bounded against malformed files and has no
 * dependency on the static lifter or generated ppu_recomp.h. */
#ifndef DCP3_GUEST_IMAGE_H
#define DCP3_GUEST_IMAGE_H

#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>

struct Dcps3GuestSegment {
    uint64_t offset = 0;
    uint64_t vaddr = 0;
    uint64_t filesz = 0;
    uint64_t memsz = 0;
    uint32_t flags = 0;
};

struct Dcps3GuestOpd {
    uint32_t opd = 0;
    uint32_t func = 0;
    uint32_t toc = 0;
};

struct Dcps3GuestFunction {
    uint32_t start = 0;
    uint32_t end = 0;
    uint32_t toc = 0;
    uint32_t opd = 0;
};

struct Dcps3GuestImport {
    std::string library;
    uint32_t nid = 0;
    uint32_t stub = 0;
};

struct Dcps3GuestSpuImage {
    uint64_t offset = 0;
    uint64_t size = 0;
    uint32_t entry = 0;
};

struct Dcps3GuestImage {
    std::vector<Dcps3GuestSegment> segments;
    std::vector<Dcps3GuestOpd> opds;
    std::vector<Dcps3GuestFunction> functions;
    std::vector<Dcps3GuestImport> imports;
    std::vector<Dcps3GuestSpuImage> spu_images;

    uint16_t e_type = 0;
    uint32_t entry_opd = 0;
    uint32_t entry_code = 0;
    uint32_t entry_toc = 0;
    uint32_t module_toc = 0;
    uint32_t opd_base = 0;
    uint32_t opd_size = 0;
    uint32_t primary_priority = 1001;
};

/* Parse a decrypted ELF64 big-endian PS3 PPU executable. Returns false and a
 * human-readable reason on malformed input or missing mandatory metadata. */
bool dcps3_guest_image_load(const char* path, Dcps3GuestImage* out, std::string* error);

/* Parse and log a compact summary prefixed with "[guest]". Never throws. */
void dcps3_guest_image_inspect(const char* path);

#endif
